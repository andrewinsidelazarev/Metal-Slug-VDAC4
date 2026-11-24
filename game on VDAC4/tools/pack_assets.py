"""Build a sector-aligned streaming DAT from the validated local ROM set."""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import struct
import zlib
import hashlib
from prepare_roms import ROOT, prepare, swap16, program_image

ALIGN = 2048
SPREAD = [sum(((value >> x) & 1) << (x * 4) for x in range(8)) for value in range(256)]


def sprite_pair(even: bytes, odd: bytes) -> bytes:
    """Neo Geo plane pairs -> 16x16 P4 tiles, low nibble is the left pixel.

    Plane 0/1 are consecutive bytes in even, plane 2/3 in odd. The right
    half is stored first in the ROM, while the DAT is in screen row order.
    """
    if len(even) != len(odd) or len(even) % 64:
        raise ValueError("C ROM pair sizes must match and contain complete tiles")
    result = bytearray(len(even) * 2)
    for tile in range(len(even) // 64):
        base = tile * 64
        for y in range(16):
            values = []
            for half in (32, 0):
                at = base + half + y * 2
                values.append(SPREAD[even[at]] | SPREAD[even[at + 1]] << 1 |
                              SPREAD[odd[at]] << 2 | SPREAD[odd[at + 1]] << 3)
            struct.pack_into("<II", result, tile * 128 + y * 8, *values)
    return bytes(result)


def fix_pixels(data: bytes) -> bytes:
    if len(data) % 32:
        raise ValueError("FIX ROM contains an incomplete tile")
    result = bytearray(len(data) * 2)
    for tile in range(len(data) // 32):
        for y in range(8):
            for pair, offset in enumerate((16, 24, 0, 8)):
                value = data[tile * 32 + offset + y]
                at = tile * 64 + y * 8 + pair * 2
                result[at], result[at + 1] = value & 15, value >> 4
    return bytes(result)


def pack(roms: Path, output: Path) -> dict:
    source = lambda name: (roms / name).read_bytes()
    sections = [
        ("PROM", program_image(source("201-p1.p1")), "68k big endian, fixed half then bank"),
        ("BIOS", swap16(source("sp-s2.sp1")), "68k big endian"),
        ("FIXC", fix_pixels(source("201-s1.s1")), "8x8 P8 tiles"),
        ("FIXB", fix_pixels(source("sfix.sfix")), "8x8 P8 tiles"),
        ("ZOOM", source("000-lo.lo")[:65536], "Neo Geo vertical shrink LUT"),
        ("M1", source("201-m1.m1"), "Z80 sound program"),
        ("SM1", source("sm1.sm1"), "Z80 system program"),
        ("C4", sprite_pair(source("201-c1.c1"), source("201-c2.c2")) +
               sprite_pair(source("201-c3.c3"), source("201-c4.c4")), "16x16 P4 tiles, low nibble first"),
        ("ADPCM", source("201-v1.v1") + source("201-v2.v2"), "YM2610 ADPCM-A/B"),
    ]
    native=ROOT/'build/assets/MSNGPU.DAT'
    hq=native if native.exists() else ROOT/'build/assets/MSLUGAT.DAT'
    if hq.exists():
        report=json.loads(hq.with_suffix('.json').read_text());hq_bytes=hq.read_bytes()
        if not report['complete'] or hashlib.sha256(hq_bytes).hexdigest()!=report['sha256']:
            raise ValueError('Complete, verified offline HQ cell catalogue required')
        sections.append(('NGPU' if native.exists() else 'HQ',hq_bytes,'4-KiB aligned ready P8 forms; direct Evo DMA -> RAM_G' if native.exists() else 'xBRZ6 + Lanczos 640x480; pen-preserving HQ recipes'))
    audio=ROOT/'build/assets/MSAUDIO.DAT'
    if audio.exists():
        report=json.loads(audio.with_suffix('.json').read_text());data=audio.read_bytes()
        if not report['complete'] or hashlib.sha256(data).hexdigest()!=report['sha256']:
            raise ValueError('Complete verified offline audio bank required')
        codec='IMA ADPCM' if report.get('music_codec')=='ima_adpcm' else 'FLAC'
        effects='IMA ADPCM' if report.get('effects_codec')=='ima_adpcm' else 'PCM16'
        sections.append(('AUDIO',data,f'{codec} music and {effects} effects'))
    hot=ROOT/'build/assets/hot-sectors.json'
    hot_sectors=json.loads(hot.read_text())['sectors'] if hot.exists() and len(sections)==11 else []
    version=5 if native.exists() else 4 if hot_sectors else 3 if len(sections)==11 else 2 if len(sections)==10 else 1
    output.parent.mkdir(parents=True, exist_ok=True)
    header = bytearray(ALIGN)
    struct.pack_into("<8sIIII", header, 0, b"MSVDAC4\0", version, ALIGN, len(sections), 0)
    manifest = {"format": "MSVDAC4", "version": version, "alignment": ALIGN, "sections": {}}
    # Write a sibling temporary file: failed conversion cannot publish a partial DAT.
    temporary = output.with_suffix(output.suffix + ".tmp")
    with temporary.open("wb") as file:
        file.write(header)
        for index, (name, data, encoding) in enumerate(sections):
            if name=='NGPU':file.write(bytes(-file.tell()%4096))
            offset = file.tell()
            crc = zlib.crc32(data)
            struct.pack_into("<16sIIII", header, 64 + index * 32,
                             name.encode("ascii"), offset, len(data), crc, 0)
            file.write(data)
            file.write(bytes((-len(data)) % ALIGN))
            manifest["sections"][name] = {"offset": offset, "bytes": len(data),
                                          "crc32": f"{crc:08x}", "encoding": encoding}
        if hot_sectors:
            # HOT: копии самых часто загружаемых секторов подряд, в исходном порядке;
            # начало выровнено на ячейку кэша Z80 (16 КиБ), чтобы закрепить её целиком.
            # HOTIDX: их исходные номера секторов (LE32, по возрастанию).
            file.flush()
            data = bytearray()
            with open(temporary, "rb") as source:
                for sector in hot_sectors:
                    source.seek(sector * 512); chunk = source.read(512)
                    if len(chunk) != 512: raise ValueError("Hot sector outside the DAT")
                    data += chunk
            index = struct.pack(f"<{len(hot_sectors)}I", *hot_sectors)
            for name, payload, encoding, align in (("HOT", bytes(data), "hot 512-byte sectors pinned in Evo RAM", 16384),
                                                   ("HOTIDX", index, "LE32 source sector numbers of HOT, ascending", ALIGN)):
                file.write(bytes((-file.tell()) % align))
                offset = file.tell(); crc = zlib.crc32(payload)
                struct.pack_into("<16sIIII", header, 64 + len(manifest["sections"]) * 32,
                                 name.encode("ascii"), offset, len(payload), crc, 0)
                file.write(payload); file.write(bytes((-len(payload)) % ALIGN))
                manifest["sections"][name] = {"offset": offset, "bytes": len(payload), "crc32": f"{crc:08x}", "encoding": encoding}
            struct.pack_into("<I", header, 16, len(manifest["sections"]))
        manifest["bytes"] = file.tell()
        struct.pack_into("<I", header, 20, zlib.crc32(header))
        file.seek(0); file.write(header)
    temporary.replace(output)
    output.with_suffix(".json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"{output.name}: {manifest['bytes']} bytes, {len(sections)} aligned sections")
    return manifest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "build/assets/MSLUG.DAT")
    args = parser.parse_args()
    prepare(ROOT / "ROM", ROOT / "build/roms")
    pack(ROOT / "build/roms", args.output)


if __name__ == "__main__":
    main()
