"""Append validated offline P8 zoom columns to aligned Metal Slug+ DAT."""
from __future__ import annotations

import argparse
from collections import Counter
from dataclasses import dataclass
from functools import lru_cache
import hashlib
import json
from pathlib import Path
import shutil
import struct
import zlib


DAT_SHA256 = "8c26c89bd926f5f15753398b0844eafb4a74474151f610d74665715e805a4666"
DAT_HEADER_BYTES = 2048
SECTOR_BYTES = 512
BANK_BYTES = 32768
MAX_RECORDS = 8192
ZCOL_DAT_ROW = 1024
DAT_ROW = struct.Struct("<16s4I")
ZCOL_HEADER = struct.Struct("<8s6I")
ZCOL_ROW = struct.Struct("<4IIHH")
MASKS = (0x0100, 0x0110, 0x1110, 0x1114, 0x5114, 0x5154, 0x5554, 0x5555,
         0x5755, 0x575d, 0xd75d, 0xd7dd, 0xf7dd, 0xf7df, 0xffdf, 0xffff)
X_SAMPLES = tuple(tuple(x for x in range(16) if mask & (1 << x)) for mask in MASKS)
PRIORITY_REPLAY = (3298, 3929, 3931, 3934)


def align(size: int, block: int) -> int:
    return (size + block - 1) & -block


def check(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def digest_file(path: Path) -> str:
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def read_base(path: Path):
    check(digest_file(path) == DAT_SHA256, "Base DAT must be exact aligned 8F35BEB9")
    with path.open("rb") as f:
        header = f.read(DAT_HEADER_BYTES)
        magic, version, alignment, count, crc = struct.unpack_from("<8s4I", header)
        check((magic, version, alignment, count) == (b"MSVDAC4\0", 5, DAT_HEADER_BYTES, 14), "Base DAT header")
        check(header[ZCOL_DAT_ROW:ZCOL_DAT_ROW + DAT_ROW.size] == bytes(DAT_ROW.size), "ZCOL header row occupied")
        check(zlib.crc32(header[:20] + bytes(4) + header[24:]) == crc, "Base DAT header CRC")
        sections = {}
        for i in range(count):
            name, at, size, row_crc, flags = DAT_ROW.unpack_from(header, 64 + i * DAT_ROW.size)
            sections[name.rstrip(b"\0").decode("ascii")] = (at, size, row_crc, flags)
        sources = {}
        for name, expected_size in (("C4", 0x1000000), ("ZOOM", 65536)):
            at, size, row_crc, flags = sections[name]
            f.seek(at)
            data = f.read(size)
            check(not flags and len(data) == expected_size and zlib.crc32(data) == row_crc, f"Base DAT {name}")
            sources[name] = data
    return header, sections, sources


@dataclass(frozen=True)
class Column:
    rows: int
    zx: int
    zy: int
    tiles: tuple[int, ...]


@dataclass(frozen=True)
class Capture:
    path: Path
    frame: int
    phase: int
    columns: tuple[Column, ...]


def read_capture(path: Path, include_full_size: bool = False) -> Capture:
    raw = path.read_bytes()
    h = struct.unpack_from("<16I", raw)
    check(raw[:8] == b"MSSCENE1" and h[2] == 1 and h[15] == len(raw), f"{path}: capture format")
    check(tuple(h[4:12]) == (64, 131072, 131136, 3048, 134184, 16384, 150568, 65536), f"{path}: capture ranges")
    vram = struct.unpack_from("<65536H", raw, h[4])
    columns = []
    x = y = rows = zx = zy = 0
    for column in range(381):
        control = vram[0x8200 + column]
        zoom = vram[0x8000 + column]
        if control & 64:
            x = (x + zx + 1) & 511
            zx = zoom >> 8 & 15
        else:
            x = vram[0x8400 + column] >> 7
            y = (512 - (control >> 7)) & 511
            rows = control & 63
            zx, zy = zoom >> 8 & 15, zoom & 255
        x_signed = x - 512 if x > 496 else x
        if not rows or (not include_full_size and zx == 15 and zy == 255) or x_signed >= 312 or x_signed + zx + 1 <= 8:
            continue
        if not any(((line + 16 - y) & 511) < min(rows, 32) * 16 for line in range(224)):
            continue
        base = column * 64
        tiles = tuple(vram[base + tile * 2] | vram[base + tile * 2 + 1] << 16 for tile in range(32))
        columns.append(Column(rows, zx, zy, tiles))
    return Capture(path, h[3], h[14] & 7, tuple(columns))


@dataclass(frozen=True)
class Recipe:
    rows: int
    zx: int
    zy: int
    palette_count: int
    mask: int
    normalized: tuple[int, ...]

    def key(self) -> tuple[int, ...]:
        prefix = b"ZCOLP8V1" + bytes((self.rows, self.zx, self.zy, self.palette_count))
        data = prefix + struct.pack(f"<{1 + len(self.normalized)}I", self.mask, *self.normalized)
        return struct.unpack("<4I", hashlib.md5(data).digest())


class Recipes:
    def __init__(self, zoom: bytes, c4: bytes):
        self.zoom = zoom
        self.c4 = c4

    @lru_cache(maxsize=None)
    def row_samples(self, rows: int, zy: int) -> tuple[tuple[int, ...], int]:
        sources = []
        for sl in range(min(rows, 32) * 16):
            low = sl & 255
            invert = bool(sl & 256)
            if invert:
                low ^= 255
            if rows > 32:
                low %= 2 * (zy + 1)
                if low > zy:
                    low = 2 * (zy + 1) - 1 - low
                    invert = not invert
            sy = self.zoom[(zy << 8) + low]
            # Reflect both the five-bit tile slot and its four-bit row.
            sources.append(sy ^ 511 if invert else sy)
        mask = 0
        for sy in sources:
            mask |= 1 << (sy >> 4)
        return tuple(sources), mask

    @lru_cache(maxsize=None)
    def recipe(self, column: Column, phase: int) -> Recipe | None:
        _, mask = self.row_samples(column.rows, column.zy)
        palettes = {}
        normalized = []
        for i, word in enumerate(column.tiles):
            if not mask & (1 << i):
                continue
            attr = word >> 16
            code = ((word & 65535) | ((attr & 0xf0) << 12)) & 0x1ffff
            if attr & 8:
                code = (code & ~7) | (phase & 7)
            elif attr & 4:
                code = (code & ~3) | (phase & 3)
            slot = palettes.setdefault(attr >> 8, len(palettes))
            if slot >= 16:
                return None
            normalized.append(code | (attr & 3) << 17 | slot << 19)
        return Recipe(column.rows, column.zx, column.zy, len(palettes), mask, tuple(normalized))

    @lru_cache(maxsize=None)
    def render(self, recipe: Recipe) -> bytes:
        y_samples, _ = self.row_samples(recipe.rows, recipe.zy)
        slots = dict(zip((i for i in range(32) if recipe.mask & (1 << i)), recipe.normalized))
        texture = bytearray()
        for sy in y_samples:
            word = slots[sy >> 4]
            code = word & 0x1ffff
            row = (sy & 15) ^ (15 if word & (2 << 17) else 0)
            palette = (word >> 19) * 16
            source = code * 128 + row * 8
            for sx in X_SAMPLES[recipe.zx]:
                sx ^= 15 if word & (1 << 17) else 0
                pen = (self.c4[source + sx // 2] >> ((sx & 1) * 4)) & 15
                texture.append(palette + pen if pen else 0)
        return bytes(texture)


def collect(captures: list[Capture], source: Recipes):
    recipes = {}
    encountered = {}
    for phase_offset in range(8):
        for capture in captures:
            phase = (capture.phase + phase_offset) & 7
            if not phase_offset:
                encountered[capture.path] = Counter()
            for column in capture.columns:
                recipe = source.recipe(column, phase)
                if recipe is None:
                    if not phase_offset:
                        encountered[capture.path][None] += 1
                    continue
                key = recipe.key()
                previous = recipes.setdefault(key, recipe)
                check(previous == recipe, "ZCOL key collision")
                if not phase_offset:
                    encountered[capture.path][key] += 1
    check(bool(recipes), "Capture corpus produced no ZCOL recipes")
    return recipes, encountered


def limit_records(recipes, encountered, captures, maximum):
    if len(recipes) <= maximum:
        return recipes
    foreground = set()
    frequency = Counter()
    for capture in captures:
        counts = encountered[capture.path]
        if capture.frame in PRIORITY_REPLAY:
            foreground.update(key for key in counts if key is not None)
        frequency.update(counts)
    # Keep dense observed frames first, then keep more frequently observed
    # recipes. Ties and payload placement retain the original co-usage order.
    ordered = sorted(recipes, key=lambda key: (key not in foreground, -frequency[key]))
    selected = set(ordered[:maximum])
    return {key: recipe for key, recipe in recipes.items() if key in selected}


def pack_section(recipes, source: Recipes):
    data_at = align(ZCOL_HEADER.size + ZCOL_ROW.size * len(recipes), BANK_BYTES)
    section = bytearray(data_at)
    locations = {}
    rows = {}
    for key, recipe in recipes.items():
        payload = source.render(recipe)
        count = (recipe.zx + 1) * min(recipe.rows, 32) * 16
        check(len(payload) == count, "ZCOL recipe geometry")
        if not any(payload):
            rows[key] = (0, count, 2)
            continue
        flags = 1 if all(payload) else 0
        offset = locations.get(payload)
        if offset is None:
            padded = align(count, SECTOR_BYTES)
            if padded > BANK_BYTES - (len(section) & (BANK_BYTES - 1)):
                section.extend(bytes(align(len(section), BANK_BYTES) - len(section)))
            offset = len(section)
            locations[payload] = offset
            section.extend(payload)
            section.extend(bytes(padded - count))
        rows[key] = (offset, count, flags)
    section.extend(bytes(align(len(section), BANK_BYTES) - len(section)))
    ZCOL_HEADER.pack_into(section, 0, b"MSZCOL01", len(rows), data_at, len(section), BANK_BYTES, 0, 0)
    for i, key in enumerate(sorted(rows)):
        ZCOL_ROW.pack_into(section, ZCOL_HEADER.size + i * ZCOL_ROW.size, *key, *rows[key])
    return section, rows, len(locations)


def reference_payload(recipe: Recipe, source: Recipes) -> bytes:
    """Cross-check every serialized recipe with direct bitwise tile addressing."""
    result = bytearray()
    for screen_y in range(min(recipe.rows, 32) * 16):
        scan_half = screen_y & 255
        reflected = screen_y >= 256
        if reflected:
            scan_half = 255 - scan_half
        if recipe.rows > 32:
            scan_half %= (recipe.zy + 1) * 2
            if scan_half > recipe.zy:
                scan_half = recipe.zy * 2 + 1 - scan_half
                reflected = not reflected
        tile, row = divmod(source.zoom[recipe.zy * 256 + scan_half], 16)
        if reflected:
            tile, row = 31 - tile, 15 - row
        bit = 1 << tile
        check(bool(recipe.mask & bit), "ZCOL mask omitted sampled tail tile")
        item = recipe.normalized[(recipe.mask & (bit - 1)).bit_count()]
        row ^= 15 if (item >> 18) & 1 else 0
        code = item & 131071
        for sx in range(16):
            if not (MASKS[recipe.zx] >> sx) & 1:
                continue
            texel = sx ^ (15 if (item >> 17) & 1 else 0)
            texel_index = code * 256 + row * 16 + texel
            pen = (source.c4[texel_index >> 1] >> (4 * (texel_index & 1))) & 15
            result.append((item >> 19) * 16 + pen if pen else 0)
    return bytes(result)


def verify_section(section, recipes, source: Recipes):
    magic, count, data_at, size, bank, flags, reserved = ZCOL_HEADER.unpack_from(section)
    check(magic == b"MSZCOL01" and count == len(recipes) and size == len(section)
          and not flags and not reserved and bank == BANK_BYTES, "ZCOL readback header")
    rows_end = ZCOL_HEADER.size + count * ZCOL_ROW.size
    check(data_at == align(rows_end, bank) and size >= data_at and size % bank == 0, "ZCOL readback alignment")
    check(not any(section[rows_end:data_at]), "ZCOL header padding")
    previous = None
    extents = {}
    canonical = {}
    for i in range(count):
        *key_words, offset, byte_count, flags = ZCOL_ROW.unpack_from(section, ZCOL_HEADER.size + i * ZCOL_ROW.size)
        key = tuple(key_words)
        check((previous is None or previous < key) and key in recipes, "ZCOL key sorting")
        previous = key
        recipe = recipes[key]
        check(byte_count == (recipe.zx + 1) * min(recipe.rows, 32) * 16, "ZCOL readback geometry")
        reference = reference_payload(recipe, source)
        if flags == 2:
            check(offset == 0 and not any(reference), "ZCOL empty flag mismatch")
            continue
        check(flags in (0, 1) and offset >= data_at and offset % SECTOR_BYTES == 0
              and byte_count <= size - offset and byte_count <= bank - (offset % bank), "ZCOL readback extent")
        body = bytes(section[offset:offset + byte_count])
        check(body == reference and any(body) and bool(flags & 1) == all(body), "ZCOL texel/opacity mismatch")
        check(extents.setdefault(offset, byte_count) == byte_count, "ZCOL dedup extent mismatch")
        check(canonical.setdefault(body, offset) == offset, "ZCOL matching bytes were not deduplicated")
    between = data_at
    for offset, byte_count in sorted(extents.items()):
        check(offset >= between and not any(section[between:offset]), "ZCOL overlapping extents or padding")
        between = offset + byte_count
    check(not any(section[between:]), "ZCOL bank tail padding")


def write_dat(base: Path, output: Path, header, section):
    offset = align(base.stat().st_size, BANK_BYTES)
    new_header = bytearray(header)
    struct.pack_into("<I", new_header, 16, 15)
    struct.pack_into("<I", new_header, 20, 0)
    DAT_ROW.pack_into(new_header, ZCOL_DAT_ROW, b"ZCOL", offset, len(section), zlib.crc32(section), 0)
    struct.pack_into("<I", new_header, 20, zlib.crc32(new_header))
    temporary = output.with_suffix(".tmp")
    check(base.resolve() != temporary.resolve(), "Temporary output would overwrite base DAT")
    with base.open("rb") as source, temporary.open("wb") as dest:
        source.seek(DAT_HEADER_BYTES)
        dest.write(new_header)
        shutil.copyfileobj(source, dest, 1 << 20)
        dest.write(bytes(offset - base.stat().st_size))
        dest.write(section)
    with base.open("rb") as source, temporary.open("rb") as trial:
        old_header = source.read(DAT_HEADER_BYTES)
        new_header = trial.read(DAT_HEADER_BYTES)
        check(old_header[:16] == new_header[:16] and old_header[24:ZCOL_DAT_ROW] == new_header[24:ZCOL_DAT_ROW]
              and old_header[ZCOL_DAT_ROW + DAT_ROW.size:] == new_header[ZCOL_DAT_ROW + DAT_ROW.size:],
              "Unexpected changes to original DAT header or bank plans")
        check(zlib.crc32(new_header[:20] + bytes(4) + new_header[24:]) == struct.unpack_from("<I", new_header, 20)[0],
              "Trial header CRC")
        while chunk := source.read(1 << 20):
            check(trial.read(len(chunk)) == chunk, "Original DAT body changed")
        check(trial.read(offset - base.stat().st_size) == bytes(offset - base.stat().st_size), "DAT section padding")
        check(trial.read() == section, "ZCOL byte-for-byte DAT readback")
    temporary.replace(output)
    return offset


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--captures", nargs="+", type=Path, required=True,
                        help="Native MSSCENE1 files or directories in co-usage order")
    parser.add_argument("--max-records", type=int, default=MAX_RECORDS,
                        help="Bound the catalogue, prioritizing known dense frames and observed usage")
    args = parser.parse_args()
    check(1 <= args.max_records <= MAX_RECORDS, "ZCOL record cap must be 1–8192")
    check(args.base.resolve() != args.output.resolve(), "Output must not overwrite base DAT")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    header, _, assets = read_base(args.base)
    input_captures = []
    seen = set()
    for path in args.captures:
        files = ([path] if path.is_file() else sorted(path.glob("scene-*.bin"),
                                                     key=lambda p: (int(p.stem.split("-")[-1]), p.name)))
        check(bool(files), f"No captures in {path}")
        for file in files:
            digest = digest_file(file)
            if digest not in seen:
                input_captures.append(read_capture(file))
                seen.add(digest)
    promoted = {frame: priority for priority, frame in enumerate(PRIORITY_REPLAY)}
    input_captures.sort(key=lambda capture: promoted.get(capture.frame, len(promoted)))
    source = Recipes(assets["ZOOM"], assets["C4"])
    collected, encountered = collect(input_captures, source)
    recipes = limit_records(collected, encountered, input_captures, args.max_records)
    section, rows, unique = pack_section(recipes, source)
    verify_section(section, recipes, source)
    section_at = write_dat(args.base, args.output, header, section)
    coverage = []
    for capture in input_captures:
        counts = encountered[capture.path]
        banks = sorted({section_at + rows[key][0] // BANK_BYTES * BANK_BYTES for key in counts
                        if key in rows and rows[key][0]})
        coverage.append({
            "path": str(capture.path), "frame": capture.frame, "phase": capture.phase,
            "nonidentity_visible_columns": len(capture.columns),
            "covered_columns": sum(count for key, count in counts.items() if key in rows),
            "palette_overflow_columns": counts[None],
            "budget_excluded_columns": sum(count for key, count in counts.items() if key is not None and key not in rows),
            "transparent_columns": sum(count for key, count in counts.items() if key in rows and rows[key][2] == 2),
            "payload_banks": [f"{bank:08X}" for bank in banks],
        })
    report = {
        "passed": True, "base_sha256": DAT_SHA256, "dat": str(args.output.resolve()),
        "dat_sha256": digest_file(args.output), "dat_bytes": args.output.stat().st_size,
        "section_at": section_at, "section_bytes": len(section), "section_crc32": f"{zlib.crc32(section):08x}",
        "dat_header_row": ZCOL_DAT_ROW, "all_animation_phases": len(rows) == len(collected),
        "records": len(rows), "record_cap": args.max_records, "eligible_recipes": len(collected), "unique_nonzero_payloads": unique,
        "opaque_records": sum(flags == 1 for _, _, flags in rows.values()),
        "transparent_records": sum(flags == 2 for _, _, flags in rows.values()),
        "metadata_bytes": ZCOL_HEADER.size + ZCOL_ROW.size * len(rows),
        "capture_count": len(coverage), "coverage": coverage,
    }
    args.output.with_suffix(".json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({key: value for key, value in report.items() if key != "coverage"}, indent=2))


if __name__ == "__main__":
    main()
