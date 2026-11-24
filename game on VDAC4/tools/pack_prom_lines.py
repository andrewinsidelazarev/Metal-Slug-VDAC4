"""Pin frequently missed native ROM tables inside the unused tail of the audio bank."""
import argparse
import math
import json
from pathlib import Path
import struct
import tempfile
import zlib

from pack_graphics_banks import HEAD, require, section

SECTORS = 4096
LINES = 64
BUDGET = 80 * 1024


def counts(path, count):
    return struct.unpack(f"<{count}I", path.read_bytes())


def make_table(rom, profiles, protected):
    uses = [0] * (SECTORS * LINES)
    misses = [0] * SECTORS
    for hits, faults in profiles:
        uses = list(map(int.__add__, uses, counts(hits, len(uses))))
        misses = list(map(int.__add__, misses, counts(faults, len(misses))))
    pages = []
    for sector in range(SECTORS):
        freq = uses[sector * LINES:(sector + 1) * LINES]
        lines = [line for line, count in enumerate(freq) if count]
        if lines:
            cost = 16 + len(lines) * 8
            priority = (misses[sector] + 0.1 * math.sqrt(sum(freq))) / cost
            pages.append((priority, sector, cost, lines))
    selected = {sector: set(lines) for sector, lines in protected.items()}
    left = BUDGET - SECTORS * 2 - sum(16 + 8 * len(lines) for lines in selected.values())
    require(left >= 0, "Transition lines exceed the pinned ROM budget")
    for _, sector, cost, lines in sorted(pages, key=lambda row: (-row[0], row[1])):
        present = selected.get(sector)
        if present:
            cost = len(set(lines) - present) * 8
        if cost <= left:
            selected.setdefault(sector, set()).update(lines)
            left -= cost
    result = bytearray(b"\xff" * (SECTORS * 2))
    for sector, line_set in sorted(selected.items()):
        lines = sorted(line_set)
        struct.pack_into("<H", result, sector * 2, len(result) // 8)
        masks = bytearray(8)
        for line in lines:
            masks[line // 8] |= 1 << (line % 8)
        result.extend(masks)
        prefix = 0
        for mask in masks:
            result.append(prefix)
            prefix += mask.bit_count()
        for line in lines:
            at = sector * 512 + line * 8
            result.extend(rom[at:at + 8])
    return result


def install(source, output, profiles, protected_path=None):
    require(source.resolve() != output.resolve(), "Use a separate output file")
    image = bytearray(source.read_bytes())
    h = bytearray(image[:HEAD])
    expect = struct.unpack_from("<I", h, 20)[0]
    struct.pack_into("<I", h, 20, 0)
    require(h[1056:1064] == b"MSFXOP01" and
            zlib.crc32(h) == expect, "Expected a verified v5 resident SFX bank")
    _, program, size, prom_crc, _ = section(h, 0)
    rom = memoryview(image)[program:program + size]
    require(size == SECTORS * 512 and zlib.crc32(rom) == prom_crc, "Wrong PROM")
    protected = {}
    if protected_path:
        plan = json.loads(protected_path.read_text(encoding="utf-8"))
        require(int(plan["prom_crc32"], 16) == prom_crc, "Wrong PROM profile")
        for address, mask in plan["sector_masks"].items():
            sector, bits = int(address), int(mask, 16)
            require(0 <= sector < SECTORS and 0 < bits < 1 << LINES, "Invalid sector mask")
            protected[sector] = [line for line in range(LINES) if bits & (1 << line)]
    table = make_table(rom, profiles, protected)
    _, audio, size, audio_crc, _ = section(h, 10)
    bank = memoryview(image)[audio:audio + size]
    require(zlib.crc32(bank) == audio_crc and bank[:8] == b"MSAUD001", "Audio checksum")
    count = struct.unpack_from("<I", bank, 20)[0]
    rows = struct.iter_unpack("<12I", bank[64:64 + 48 * count])
    last_audio = max(r[i] + r[i + 1] for r in rows for i in (4, 7))
    old_start = size
    if any(h[1072:1096]):
        tag, offset, length, crc, source_crc = struct.unpack_from("<8s4I", h, 1072)
        old_start = offset - audio
        require(tag == b"MSPRPIN1" and source_crc == prom_crc and last_audio <= old_start
                and 0 < length <= size - old_start and zlib.crc32(bank[old_start:old_start+length]) == crc,
                "Invalid existing PROM table")
        bank[old_start:old_start+length] = bytes(length)
    at = (size - len(table)) & ~511
    require(last_audio <= at and not any(bank[at:at + len(table)]), "No unused bank space")
    bank[at:at + len(table)] = table
    struct.pack_into("<I", h, 64 + 32 * 10 + 24, zlib.crc32(bank))
    struct.pack_into("<8s4I", h, 1072, b"MSPRPIN1", audio + at, len(table),
                     zlib.crc32(table), prom_crc)
    _, hot, hot_size, _, _ = section(h, 11)
    _, idx, idx_size, _, _ = section(h, 12)
    require(idx_size == hot_size // 512 * 4, "HOT index size")
    for i, (sector,) in enumerate(struct.iter_unpack("<I", image[idx:idx + idx_size])):
        pos = sector * 512
        if audio + min(at, old_start) <= pos < audio + size:
            dst = hot + i * 512
            image[dst:dst + 512] = image[pos:pos + 512]
    struct.pack_into("<I", h, 64 + 32 * 11 + 24, zlib.crc32(memoryview(image)[hot:hot + hot_size]))
    struct.pack_into("<I", h, 20, zlib.crc32(h))
    image[:HEAD] = h
    with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as tmp:
        temp = Path(tmp.name)
    try:
        temp.write_bytes(image)
        temp.replace(output)
    finally:
        temp.unlink(missing_ok=True)
    return len(table)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--profile", type=Path, nargs=2, action="append", default=[],
                        metavar=("LINE_USES", "SECTOR_MISSES"))
    parser.add_argument("--protect-lines", type=Path, help="measured scene-entry ROM line masks")
    opts = parser.parse_args()
    if not opts.profile and not opts.protect_lines:
        parser.error("a measured profile or a protected line plan is required")
    print("Pinned PROM bytes", install(opts.source, opts.output, opts.profile, opts.protect_lines))
