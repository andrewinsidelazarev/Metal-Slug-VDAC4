"""Append page-local zlib streams for the native graphics used by the game."""

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import tempfile
import zlib


BANK, PAGE, SECTOR = 32768, 16384, 512
HEAD, DIRECTORY = 2048, 1280
DESCRIPTOR = struct.Struct("<8s6I")
ENTRY = struct.Struct("<HH")


def aligned(n, size):
    return (n + size - 1) // size * size


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read_at(stream, offset, n):
    stream.seek(offset)
    data = stream.read(n)
    require(len(data) == n, f"Short DAT read at {offset:#x}")
    return data


def section(header, slot):
    where = 1024 if slot == 14 else 64 + slot * 32
    return struct.unpack_from("<16s4I", header, where)


def graphics_ranges(stream, header):
    name, base, size, _, _ = section(header, 9)
    h = struct.unpack("<32I", read_at(stream, base, 128))
    require(name.rstrip(b"\0") == b"NGPU" and read_at(stream, base, 8) == b"MSOBJDM4"
            and h[9] == size and h[23] == BANK, "Unexpected native graphics layout")
    parts = read_at(stream, base + h[7], h[5] * 16)
    banks = {base + (offset // BANK * BANK) for offset, in struct.iter_unpack("<I12x", parts)}
    for start in h[24:26]:
        banks.update(base + start + page * BANK for page in range(128))
    tiles = read_at(stream, base + h[29], 4096)
    banks.update(base + offset for offset, in struct.iter_unpack("<I", tiles) if offset != 0xffffffff)
    sources = [(base + h[8], base + size, banks)]

    name, base, size, _, _ = section(header, 14)
    magic, count, data_at, length, bank, tail, reserved = struct.unpack("<8s6I", read_at(stream, base, 32))
    require(name.rstrip(b"\0") == b"ZCOL" and length == size and bank == BANK and not reserved
            and ((magic == b"MSZCOL01" and not tail and 32 + 24*count <= data_at)
                 or (magic == b"MSZCOL02" and data_at < tail <= size - 24*count and not tail % BANK)),
            "Unexpected ZCOL layout")
    zoom = set()
    for offset, flags in struct.iter_unpack("<16xI2xH", read_at(stream, base + (tail or 32), count * 24)):
        if flags != 2:
            require(data_at <= offset < (tail or size), "Column outside bitmap area")
            zoom.add(base + offset // BANK * BANK)
    sources.append((base + data_at, max(zoom) + BANK, zoom))
    require(sources[-1][1] <= base + size, "ZCOL data outside its section")
    for first, end, used in sources:
        require(not ((first | end) % BANK) and
                all(key % BANK == 0 and first <= key < end for key in used), "Invalid graphics bank")
    return sources


def observed_banks(path):
    offsets = []
    for line in path.read_text(errors="replace").splitlines():
        m = re.search(r"MS SCENE BANKS .*?offsets=([0-9a-fA-F,]+)", line)
        if m:
            offsets.extend(key for token in m[1].split(",") if (key := int(token, 16)))
    return offsets


def sound_attacks(stream, header, log):
    name, base, size, _, _ = section(header, 10)
    entry = read_at(stream, base, 32)
    count = struct.unpack_from("<I", entry, 20)[0]
    require(name.rstrip(b"\0") == b"AUDIO" and entry[:8] == b"MSAUD001" and 0 < count <= 512,
            "Invalid native sound bank")
    clips = {r[0]: r for r in struct.iter_unpack("<12I", read_at(stream, base + 64, count * 48))}
    calls = Counter(int(match[1], 16) for line in log.read_text(errors="replace").splitlines()
                    if (match := re.fullmatch(r"\[sound-event\] \d+ 2 ([\da-fA-F]+)", line)))
    require(calls and calls.keys() <= clips.keys(), "Wrong sound capture for this bank")
    # Frequency only affects which starts fit when RAM is fragmented. Each
    # long effect contributes about 46 ms at the mixer rate.
    blocks = {}
    for descriptor in dict.fromkeys([*(d for d, _ in calls.most_common()), *clips]):
        clip = clips[descriptor]
        if (clip[1] & 11) != 9:
            continue
        at, length = clip[4:6] if clip[5] else clip[7:9]
        require(at + length <= size and (at | length) % 1024 == 0, "Invalid IMA attack")
        for block in range(at // 1024, at // 1024 + min(clip[3], length // 1024)):
            if block <= 65535 and len(blocks) < 256:
                blocks.setdefault(block, None)
    data = b"".join(read_at(stream, base + block * 1024, 1024) for block in blocks)
    return list(blocks), data


def pack(source, output, logs, sound_log=None):
    require(source.resolve() != output.resolve(), "Source and output must differ")
    output.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as raw:
        header = bytearray(read_at(raw, 0, HEAD))
        magic, version, head_size, sections, crc = struct.unpack_from("<8s4I", header)
        struct.pack_into("<I", header, 20, 0)
        require((magic, version, head_size, sections) == (b"MSVDAC4\0", 5, HEAD, 15)
                and zlib.crc32(header) == crc and not any(header[DIRECTORY:]), "Expected original game DAT")
        _, end_base, end_len, _, _ = section(header, 14)
        raw_end = source.stat().st_size
        require(aligned(end_base + end_len, HEAD) == raw_end, "Unexpected original DAT length")
        index_at = aligned(raw_end, PAGE)
        payload_base = index_at + PAGE
        ranges = graphics_ranges(raw, header)
        used = set.union(*(r[2] for r in ranges))
        events = {str(log): observed_banks(log) for log in logs}
        for log, keys in events.items():
            require(keys and set(keys) <= used, f"Wrong graphics catalog for {log}")
        warm_count = struct.unpack_from("<I", header, 520)[0]
        require(header[512:520] == b"MSWARM01" and warm_count <= 48, "Invalid warm list")
        warm = struct.unpack_from(f"<{warm_count}I", header, 524)
        order = dict.fromkeys([*warm, *(k for keys in events.values() for k in keys), *sorted(used)])
        require(order.keys() <= used, "Warm list outside graphics data")
        blocks, attack_data = sound_attacks(raw, header, sound_log) if sound_log else ([], b"")
        attack_pages = [attack_data[n:n + PAGE].ljust(PAGE, b"\0") for n in range(0, len(attack_data), PAGE)]
        pages, fills, records = [], [], {}
        for key in order:
            compressed = zlib.compress(read_at(raw, key, BANK), 6)
            stored = aligned(len(compressed), SECTOR)
            if stored > PAGE:
                continue
            # Keep banks used together near each other, including the launch sequence.
            candidates = [p for p in range(max(0, len(pages) - 4), len(pages)) if fills[p] + stored <= PAGE]
            if candidates:
                p = max(candidates, key=fills.__getitem__)
            else:
                p = len(pages)
                pages.append(bytearray(PAGE))
                fills.append(0)
            at = fills[p]
            pages[p][at:at + len(compressed)] = compressed
            records[key] = (((len(attack_pages) + p) * PAGE + at) // SECTOR, aligned(len(compressed), 4))
            fills[p] += stored
        table = bytearray()
        descriptors = []
        for first, end, _ in ranges:
            descriptors.extend((first, (end - first) // BANK))
            for k in range(first, end, BANK):
                table.extend(ENTRY.pack(*records.get(k, (0, 0))))
        require(0 < len(table) <= 8192, "Graphics index exceeds ESP directory capacity")
        DESCRIPTOR.pack_into(header, DIRECTORY, b"MSZIP002", zlib.crc32(table), *descriptors, len(records))
        if blocks:
            at = DIRECTORY + DESCRIPTOR.size
            checks = [zlib.crc32(page) for page in attack_pages]
            struct.pack_into(f"<8sI{len(blocks)}H{len(checks)}I", header, at,
                             b"MSATK002", len(blocks), *blocks, *checks)
        struct.pack_into("<I", header, 20, zlib.crc32(header))
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as tmp:
            temporary = Path(tmp.name)
        try:
            with temporary.open("wb") as dest:
                dest.write(header)
                raw.seek(HEAD)
                shutil.copyfileobj(raw, dest, 1 << 20)
                dest.seek(index_at)
                dest.write(table)
                dest.seek(payload_base)
                for page in (*attack_pages, *pages):
                    dest.write(page)
            with temporary.open("rb") as dest:
                require(read_at(dest, 0, HEAD) == header and read_at(dest, index_at, len(table)) == table,
                        "Written graphics header or index differs")
                raw.seek(HEAD)
                dest.seek(HEAD)
                while data := raw.read(1 << 20):
                    require(dest.read(len(data)) == data, "Original DAT payload changed")
                for i, page in enumerate(attack_pages):
                    require(read_at(dest, payload_base + i * PAGE, PAGE) == page, "Written IMA attack page differs")
                for key, (sector, stream_size) in records.items():
                    stream_at = payload_base + sector * SECTOR
                    block = read_at(dest, stream_at, aligned(stream_size, SECTOR))
                    require(stream_at % PAGE + len(block) <= PAGE, "Bank crossed an Evo page")
                    decoder = zlib.decompressobj()
                    decoded = decoder.decompress(block[:stream_size], BANK + 1)
                    require(decoder.eof and len(decoder.unused_data) <= 3 and not any(decoder.unused_data)
                            and not decoder.unconsumed_tail and not any(block[stream_size:])
                            and decoded == read_at(raw, key, BANK), f"Bank differs at {key:#x}")
                dest.seek(0)
                digest = hashlib.file_digest(dest, "sha256").hexdigest()
            temporary.replace(output)
        finally:
            temporary.unlink(missing_ok=True)
    return {"bytes": output.stat().st_size, "sha256": digest, "original_bytes": raw_end,
            "index_bytes": len(table), "used_banks": len(used), "packed_banks": len(records),
            "resident_sfx_blocks": blocks, "attack_bytes": len(attack_data),
            "payload_pages": len(pages), "payload_wire_bytes": sum(n for _, n in records.values()),
            "sampled_stalls": {key: {"offset_mentions": len(items), "distinct": len(set(items)),
                "packed_distinct": len(set(items) & records.keys()),
                "raw_distinct_bytes": len(set(items)) * BANK,
                "packed_distinct_wire_bytes": sum(records[k][1] if k in records else BANK for k in set(items))}
                for key, items in events.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--log", action="append", default=[], type=Path)
    parser.add_argument("--sound-log", type=Path, help="native game sound-event capture")
    parser.add_argument("--object-layout", type=Path, help="verified placement of co-visible P8 parts")
    args = parser.parse_args()
    if args.object_layout:
        from pack_object_layout import relocate
        require(args.source.resolve() != args.output.resolve(), "Source and destination coincide")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=args.output.parent, delete=False) as intermediate:
            raw = Path(intermediate.name)
        try:
            placement = relocate(args.source, raw, args.object_layout)
            report = pack(raw, args.output, args.log, args.sound_log)
            report["object_layout"] = placement
        finally:
            raw.unlink(missing_ok=True)
    else:
        report = pack(args.source, args.output, args.log, args.sound_log)
    print(json.dumps(report, indent=2))
