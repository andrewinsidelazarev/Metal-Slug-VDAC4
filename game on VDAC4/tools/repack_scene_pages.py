"""Repack verified GPU zlib banks into 16 KiB Evo pages using native bank-access captures."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import struct
import tempfile
import zlib

from pack_graphics_banks import (BANK, PAGE, SECTOR, HEAD, DIRECTORY, DESCRIPTOR, ENTRY,
                                 aligned, read_at, require, section)


def capture(path, keys):
    rows = []
    for line in path.read_text().splitlines():
        if not line.startswith("FILL "):
            continue
        match = re.fullmatch(r"FILL (\d+) ([0-9a-fA-F]+) (\d+)", line)
        require(match is not None, f"Invalid native fill in {path}")
        tick, key, size = int(match[1]), int(match[2], 16), int(match[3])
        require(not rows or tick >= rows[-1][0], f"Unordered capture in {path}")
        if key in keys and size == BANK:
            rows.append((tick, key))
    require(rows, f"No matching packed banks in {path}")
    return rows


def place(pages, sizes, traces):
    """Prefer banks read together, without increasing the initial number of pages."""
    members = [set(page) for page in pages]
    counts = Counter()
    affinity = {key: Counter() for key in sizes}
    for trace in traces:
        for index, (tick, key) in enumerate(trace):
            counts[key] += 1
            for earlier_tick, other in reversed(trace[max(0, index-18):index]):
                delta = tick - earlier_tick
                if delta > 60:
                    break
                if other != key:
                    weight = 60 // (1 + delta // 4)
                    affinity[key][other] += weight
                    affinity[other][key] += weight
    location = {key: page for page, keys in enumerate(members) for key in keys}
    free = [PAGE - sum(sizes[k] for k in keys) for keys in members]

    def move(key, source, target):
        members[source].remove(key)
        members[target].add(key)
        free[source] += sizes[key]
        free[target] -= sizes[key]
        location[key] = target

    for _ in range(8):
        changed = False
        for key in sorted(counts, key=lambda k: (-counts[k], k)):
            source = location[key]
            scores = Counter()
            for other, weight in affinity[key].items():
                scores[location[other]] += weight
            best = 0
            action = None
            for target, total in scores.items():
                gain = total - scores[source]
                if source == target or gain <= 0:
                    continue
                if sizes[key] <= free[target] and gain > best:
                    best, action = gain, (target, None)
                for displaced in sorted(members[target]):
                    difference = sizes[key] - sizes[displaced]
                    if difference > free[target] or -difference > free[source]:
                        continue
                    weights = affinity[displaced]
                    combined = (gain + sum(weights.get(k, 0) for k in members[source])
                                - sum(weights.get(k, 0) for k in members[target])
                                - 2 * weights.get(key, 0))
                    if combined > best:
                        best, action = combined, (target, displaced)
            if action is not None:
                target, displaced = action
                move(key, source, target)
                if displaced is not None:
                    move(displaced, target, source)
                changed = True
        if not changed:
            break
    return members


def tighter(raw, original):
    best = original
    for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FILTERED):
        compressor = zlib.compressobj(9, zlib.DEFLATED, zlib.MAX_WBITS, 8, strategy)
        data = compressor.compress(raw) + compressor.flush()
        size = aligned(len(data), 4)
        if size < len(best):
            best = data.ljust(size, b"\0")
    return best


def repack(source, output, traces):
    require(source.resolve() != output.resolve(), "Input and output must differ")
    output.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as src:
        header = bytearray(read_at(src, 0, HEAD))
        checksum = struct.unpack_from("<I", header, 20)[0]
        struct.pack_into("<I", header, 20, 0)
        require(header[:8] == b"MSVDAC4\0" and zlib.crc32(header) == checksum, "Invalid DAT header")
        _, base, length, _, _ = section(header, 14)
        index_at = aligned(base + length, PAGE)
        payload = index_at + PAGE
        magic, checksum, a, n, b, m, count = DESCRIPTOR.unpack_from(header, DIRECTORY)
        require(magic == b"MSZIP002" and 0 < n+m <= 2048, "Invalid GPU directory")
        table = bytearray(read_at(src, index_at, (n+m)*ENTRY.size))
        require(zlib.crc32(table) == checksum, "Invalid GPU directory CRC")
        keys = [a+i*BANK for i in range(n)] + [b+i*BANK for i in range(m)]
        streams, row_numbers, old_pages = {}, {}, {}
        first = None
        for row, (sector, size) in enumerate(ENTRY.iter_unpack(table)):
            if not size:
                require(not sector, "Invalid empty entry")
                continue
            require(not size%4 and size <= PAGE-sector*SECTOR%PAGE, "Split GPU stream")
            key = keys[row]
            raw = read_at(src, key, BANK)
            original = read_at(src, payload + sector*SECTOR, size)
            require(zlib.decompress(original) == raw, f"Source differs at {key:#x}")
            streams[key] = tighter(raw, original)
            row_numbers[key] = row
            old_pages[key] = sector*SECTOR//PAGE
            first = old_pages[key] if first is None else min(first, old_pages[key])
        require(len(streams) == count and first is not None, "Incorrect bank count")
        audio_dir = DIRECTORY + DESCRIPTOR.size
        audio_pages = ((struct.unpack_from("<I", header, audio_dir+8)[0]+15)//16
                       if header[audio_dir:audio_dir+8] == b"MSATK002" else 0)
        require(first >= audio_pages, "GPU stream overlaps resident audio")

        pages = [[] for _ in range(max(old_pages.values())-first+1)]
        for key, page in old_pages.items():
            pages[page-first].append(key)
        sizes = {key: aligned(len(data), SECTOR) for key, data in streams.items()}
        pages = place(pages, sizes, [capture(trace, streams) for trace in traces])
        while not pages[-1]:
            pages.pop()
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as tmp:
            name = Path(tmp.name)
        try:
            with name.open("wb") as dst:
                src.seek(0)
                remaining = payload + first*PAGE
                while remaining:
                    chunk = src.read(min(remaining, 1 << 20))
                    require(chunk, "Short DAT prefix")
                    dst.write(chunk)
                    remaining -= len(chunk)
                for page, members in enumerate(pages, first):
                    contents = bytearray(PAGE)
                    offset = 0
                    for key in sorted(members):
                        data = streams[key]
                        sector = (page*PAGE + offset)//SECTOR
                        require(offset+sizes[key] <= PAGE and sector <= 65535, "GPU page overflow")
                        contents[offset:offset+len(data)] = data
                        ENTRY.pack_into(table, row_numbers[key]*ENTRY.size, sector, len(data))
                        offset += sizes[key]
                    dst.write(contents)
                struct.pack_into("<I", header, DIRECTORY+8, zlib.crc32(table))
                struct.pack_into("<I", header, 20, zlib.crc32(header))
                dst.seek(0)
                dst.write(header)
                dst.seek(index_at)
                dst.write(table)
            with name.open("rb") as dst:
                for key, row in row_numbers.items():
                    sector, size = ENTRY.unpack_from(table, row*ENTRY.size)
                    raw = read_at(src, key, BANK)
                    stream = read_at(dst, payload+sector*SECTOR, size)
                    require(zlib.decompress(stream) == raw, f"Output differs at {key:#x}")
                dst.seek(0)
                digest = hashlib.file_digest(dst, "sha256").hexdigest()
            name.replace(output)
        finally:
            name.unlink(missing_ok=True)
    return {"sha256":digest, "banks":count, "pages":len(pages),
            "bytes":sum(map(len, streams.values())), "captures":[str(t) for t in traces]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("captures", type=Path, nargs="+")
    args = parser.parse_args()
    print(json.dumps(repack(args.source,args.output,args.captures),indent=2))

