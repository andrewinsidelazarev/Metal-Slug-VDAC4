"""Bake columns for dense captured scenes while preserving installed RAM_G bank addresses."""
import argparse
import json
from pathlib import Path
import struct
import tempfile
import zlib

from pack_zcol import (BANK_BYTES, DAT_HEADER_BYTES, DAT_ROW, MAX_RECORDS, Recipes,
                       ZCOL_DAT_ROW, ZCOL_HEADER, ZCOL_ROW, align, check, read_capture,
                       reference_payload)


def extend(source, output, captures):
    check(source.resolve() != output.resolve(), "Distinct output required")
    with source.open("rb") as stream:
        header = bytearray(stream.read(DAT_HEADER_BYTES))
        crc, = struct.unpack_from("<I", header, 20)
        struct.pack_into("<I", header, 20, 0)
        check(zlib.crc32(header) == crc and header[:8] == b"MSVDAC4\0" and not any(header[1280:]),
              "Expected original unpacked DAT")

        def section(row, expected):
            name, at, size, crc, flags = DAT_ROW.unpack_from(header, row)
            stream.seek(at)
            data = stream.read(size)
            check(name.rstrip(b"\0") == expected and not flags and len(data) == size
                  and zlib.crc32(data) == crc, "Invalid " + expected.decode())
            return at, data

        recipes = Recipes(section(64+4*32, b"ZOOM")[1], section(64+7*32, b"C4")[1])
        base, old = section(ZCOL_DAT_ROW, b"ZCOL")
        magic, count, first, size, bank, unused, reserved = ZCOL_HEADER.unpack_from(old)
        check((magic, size, bank, unused, reserved) == (b"MSZCOL01", len(old), BANK_BYTES, 0, 0)
              and source.stat().st_size == base + size and 32+count*24 <= first, "Unexpected source ZCOL")
        rows = {}
        location = {}
        for *key, at, n, flags in ZCOL_ROW.iter_unpack(old[32:32+24*count]):
            rows[tuple(key)] = (at, n, flags)
            if flags != 2:
                check(first <= at and at+n <= size, "Old bitmap outside ZCOL")
                location[old[at:at+n]] = at
        check(len(rows) == count and list(rows) == sorted(rows), "Invalid original column directory")
        # Keep existing bitmap addresses, including the demo's ahead-of-time
        # bank hints and the absolute addresses used by its opacity tables.
        last_bitmap = max((at//bank+1)*bank for at, _, flags in rows.values() if flags != 2)
        footer = struct.unpack_from("<8s4I", old, size-24)
        op_start = size-24-footer[1]
        check(footer[0] == b"MSOPAC01" and last_bitmap <= op_start and
              zlib.crc32(old[op_start:-24]) == footer[2], "Invalid original opacity table")
        new = bytearray(old[:last_bitmap])
        initial = dict(rows)
        added = {}
        for path in captures:
            scene = read_capture(path)
            for column in scene.columns:
                recipe = recipes.recipe(column, scene.phase)
                if recipe is None:
                    continue
                key = recipe.key()
                if key in added:
                    check(added[key] == recipe, "Column key collision")
                    continue
                texels = recipes.render(recipe)
                if key in initial:
                    at, n, flags = initial[key]
                    check(n == len(texels) and (not any(texels) if flags == 2 else old[at:at+n] == texels),
                          "Old column key has different texels")
                    continue
                check(texels == reference_payload(recipe, recipes), "Native ROM sampling mismatch")
                if any(texels):
                    at = location.get(texels)
                    if at is None:
                        n = align(len(texels), 512)
                        if n > bank - len(new) % bank:
                            new.extend(bytes(align(len(new), bank)-len(new)))
                        at = len(new)
                        new.extend(texels)
                        new.extend(bytes(n-len(texels)))
                        location[texels] = at
                    rows[key] = (at, len(texels), int(all(texels)))
                else:
                    rows[key] = (0, len(texels), 2)
                added[key] = recipe
        check(added and len(rows) <= MAX_RECORDS, "Column count outside supported range")
        index = align(len(new), bank)
        new.extend(bytes(index-len(new)))
        for key in sorted(rows):
            new.extend(ZCOL_ROW.pack(*key, *rows[key]))
        masks = old[op_start:]
        new.extend(bytes(align(len(new)+len(masks), bank)-len(new)-len(masks)))
        new.extend(masks)
        ZCOL_HEADER.pack_into(new, 0, b"MSZCOL02", len(rows), first, len(new), bank, index, 0)
        for key, recipe in added.items():
            at, n, flags = rows[key]
            if flags != 2:
                check(new[at:at+n] == recipes.render(recipe), "Packed column payload differs")
        check(new[first:last_bitmap] == old[first:last_bitmap] and new[-len(masks):] == masks,
              "Installed column or opacity bytes moved")
        DAT_ROW.pack_into(header, ZCOL_DAT_ROW, b"ZCOL", base, len(new), zlib.crc32(new), 0)
        struct.pack_into("<I", header, 20, zlib.crc32(header))
        output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as dest:
            path = Path(dest.name)
            try:
                dest.write(header)
                stream.seek(len(header))
                left = base-len(header)
                while left:
                    chunk = stream.read(min(left, 1 << 20))
                    check(chunk, "Truncated base DAT")
                    dest.write(chunk)
                    left -= len(chunk)
                dest.write(new)
            except BaseException:
                dest.close()
                path.unlink(missing_ok=True)
                raise
    try:
        with path.open("rb") as f:
            check(f.read(len(header)) == header, "DAT header readback failed")
            f.seek(base)
            check(f.read() == new, "ZCOL readback failed")
        path.replace(output)
    finally:
        path.unlink(missing_ok=True)
    return {"previous_columns": count, "additional_columns": len(added), "index_bytes": len(rows)*24,
            "additional_bitmap_banks": (index-last_bitmap)//bank, "captured_frames": len(captures)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("captures", type=Path, nargs="+")
    args = parser.parse_args()
    print(json.dumps(extend(args.source, args.output, args.captures), indent=2))
