"""Validate the local NGH-201 set and stage canonical names without changing ROM/."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import zlib

ROOT = Path(__file__).resolve().parents[1]
# Metal Slug MAME set, matching third_party/metalslug/src/game.c.
ROMS = {
    "201-p1.p1": ("201-p1.bin", 0x200000, 0x08D8DAA5),
    "201-s1.s1": ("201-s1.bin", 0x020000, 0x2F55958D),
    "201-m1.m1": ("201-m1.bin", 0x020000, 0xC28B3253),
    "201-v1.v1": ("201-v1.bin", 0x400000, 0x23D22ED1),
    "201-v2.v2": ("201-v2.bin", 0x400000, 0x472CF9DB),
    "201-c1.c1": ("201-c1.bin", 0x400000, 0x72813676),
    "201-c2.c2": ("201-c2.bin", 0x400000, 0x96F62574),
    "201-c3.c3": ("201-c3.bin", 0x400000, 0x5121456A),
    "201-c4.c4": ("201-c4.bin", 0x400000, 0xF4AD59A3),
    "sp-s2.sp1": ("sp-s2.sp1", 0x020000, 0x9036D879),
    "sfix.sfix": ("sfix.sfix", 0x020000, 0xC2EA0CFD),
    "sm1.sm1": ("sm1.sm1", 0x020000, 0x94416D67),
    "000-lo.lo": ("000-lo.lo", 0x020000, 0x5A86CFF2),
}


def validate(data: bytes, size: int, crc: int, name: str) -> None:
    actual = zlib.crc32(data)
    if len(data) != size or actual != crc:
        raise ValueError(f"{name}: expected {size} bytes / CRC {crc:08x}, "
                         f"got {len(data)} / {actual:08x}")


def swap16(data: bytes) -> bytes:
    if len(data) % 2:
        raise ValueError("word-swapped ROM has an odd length")
    result = bytearray(len(data))
    result[0::2], result[1::2] = data[1::2], data[0::2]
    return bytes(result)


def program_image(data: bytes) -> bytes:
    if len(data) != 0x200000:
        raise ValueError("NGH-201 P1 must be exactly 2 MiB")
    return swap16(data[0x100000:] + data[:0x100000])


def prepare(source: Path, output: Path) -> dict:
    source, output = source.resolve(), output.resolve()
    if output == source or source in output.parents:
        raise ValueError("staging directory must be outside the input ROM directory")
    # Validate the entire set before publishing any staged file.
    records = []
    for canonical, (alias, size, crc) in ROMS.items():
        path = source / canonical
        if not path.is_file():
            path = source / alias
        data = path.read_bytes()
        validate(data, size, crc, path.name)
        records.append((canonical, path, data, crc))
    output.mkdir(parents=True, exist_ok=True)
    manifest = {"set": "mslug", "bios": "sp-s2.sp1", "files": {}}
    for canonical, path, data, crc in records:
        target = output / canonical
        if target.resolve() == path.resolve():
            raise ValueError("input and staging paths overlap")
        shutil.copyfile(path, target)
        manifest["files"][canonical] = {
            "source": path.name, "bytes": len(data), "crc32": f"{crc:08x}",
            "sha256": hashlib.sha256(data).hexdigest(),
        }
    prom = program_image((output / "201-p1.p1").read_bytes())
    # Program image is an input to the target memory bus, not an executable for Evo.
    (output.parent / "program_68k.bin").write_bytes(prom)
    (output.parent / "rom_manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Validated {len(records)} ROMs: Metal Slug NGH-201 + MVS BIOS")
    return manifest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom-dir", type=Path, default=ROOT / "ROM")
    parser.add_argument("--output", type=Path, default=ROOT / "build" / "roms")
    args = parser.parse_args()
    prepare(args.rom_dir, args.output)


if __name__ == "__main__":
    main()
