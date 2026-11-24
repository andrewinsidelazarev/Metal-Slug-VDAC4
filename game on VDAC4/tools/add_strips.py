"""Append background strips to a packed MSLUG.DAT: one zlib stream per background source.

Why: background columns scroll in from a screen edge and stay on screen for many frames, but their parts
are spread over 8-32 KiB banks of which a frame uses about a quarter, so banks keep being evicted and
loaded again. A strip is every part of one background source (a sprite column written by the game's
scroll-plane code, kind 0) in part order. The renderer loads it once into RAM_G with one E6 (BL616
INFLATE) when the column is on screen or just off it (StripIndex, include/strip_index.h).

Background sources come from record logs of a build with MS_GFX_RECORD=1: "MS GD <tick> +offset/size"
lines where bit 15 of the size marks a part drawn for a background sprite. Strips are laid out in order
of first appearance, so the columns of one stretch of scrolling share Evo pages and SD reads.

Layout: the file is padded to a 16 KiB page; the strip table (12-byte rows, ascending first part) starts
there, the streams on the following pages; a stream never crosses a 16 KiB page; the file ends on a page
and at least 64 KiB past the last stream, so every RAM_G key range (stream offset + inflated size) lies
inside the file. Header byte 720: "MSSTRP01", table offset, rows, table CRC32, file size.

usage: add_strips.py <source MSLUG.DAT> <output MSLUG.DAT> <record log>... [--report file.json]
"""
import argparse
import collections
import json
import re
import struct
import zlib
from pathlib import Path

HEAD, PAGE, SECTOR, STRIP_AT = 2048, 16384, 512, 720
ROW = struct.Struct('<HHHHI')


def require(ok, message):
    if not ok:
        raise SystemExit('add_strips: ' + message)


def section(header, slot):
    return struct.unpack_from('<16s4I', header, 1024 if slot == 14 else 64 + slot * 32)


def background_offsets(paths):
    """Absolute part offsets drawn for background sprites, with the first tick each was seen."""
    first = {}
    pattern = re.compile(r'MS GD (\d+)(.*)')
    for path in paths:
        for line in open(path, encoding='utf-8', errors='replace'):
            m = pattern.search(line)
            if not m:
                continue
            tick = int(m.group(1))
            for token in m.group(2).split():
                if token[0] != '+':
                    continue
                offset, size = token[1:].split('/')
                if int(size, 16) & 0x8000:
                    first.setdefault(int(offset, 16), tick)
    return first


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('source', type=Path); ap.add_argument('output', type=Path)
    ap.add_argument('records', nargs='+', type=Path); ap.add_argument('--report', type=Path)
    a = ap.parse_args()
    require(a.source.resolve() != a.output.resolve(), 'source and output coincide')
    data = bytearray(a.source.read_bytes())
    header = bytearray(data[:HEAD])
    magic, version, head_size, sections, crc = struct.unpack_from('<8s4I', header)
    probe = bytearray(header); struct.pack_into('<I', probe, 20, 0)
    require((magic, version, head_size) == (b'MSVDAC4\0', 5, HEAD) and zlib.crc32(probe) == crc, 'not a v5 game DAT or header CRC')
    require(header[1280:1288] in (b'MSZIP003', b'MSZIP004'), 'expected a DAT with split packed banks')
    require(not any(header[STRIP_AT:STRIP_AT + 32]), 'header bytes 720..751 are in use (strips already added?)')

    name, base, length, _, _ = section(header, 9)
    require(name.rstrip(b'\0') == b'NGPU' and data[base:base + 8] == b'MSOBJDM4', 'NGPU section')
    h = struct.unpack_from('<32I', data, base)
    sources = [struct.unpack_from('<4I4H', data, base + h[6] + i * 24) for i in range(h[4])]
    parts = [struct.unpack_from('<IIIHBB', data, base + h[7] + i * 16) for i in range(h[5])]

    owners = collections.defaultdict(list)
    for index, s in enumerate(sources):
        for p in range(s[4], s[4] + s[5]):
            owners[base + parts[p][0]].append(index)
    seen = background_offsets(a.records)
    require(seen, 'no background parts in the records (record build with the background flag?)')
    first_tick = {}
    unowned = ambiguous = 0
    for offset, tick in seen.items():
        found = owners.get(offset)
        if not found:
            unowned += 1; continue
        if len(found) > 1:
            ambiguous += 1
        for index in found:
            if index not in first_tick or tick < first_tick[index]:
                first_tick[index] = tick

    # One strip per distinct part range: sources with the same parts share it.
    strips = {}; firsts = set()
    for index in sorted(first_tick, key=lambda i: (first_tick[i], i)):
        s = sources[index]
        key = (s[4], s[5])
        if s[4] in firsts:   # the table is keyed by the first part
            continue
        firsts.add(s[4])
        raw = b''.join(bytes(data[base + parts[p][0]:base + parts[p][0] + parts[p][3]]) for p in range(s[4], s[4] + s[5]))
        if not raw or len(raw) % SECTOR or len(raw) > 127 * SECTOR:
            continue
        packed = zlib.compress(raw, 9)
        if (len(packed) + SECTOR - 1) // SECTOR * SECTOR > PAGE:
            continue
        strips[key] = (raw, packed)

    count = len(strips)
    index_at = (len(data) + PAGE - 1) // PAGE * PAGE
    payload = (index_at + count * ROW.size + PAGE - 1) // PAGE * PAGE
    out = bytearray(data); out.extend(bytes(payload - len(out)))
    rows = {}
    at = payload
    for key, (raw, packed) in strips.items():      # first-appearance order
        stored = (len(packed) + SECTOR - 1) // SECTOR * SECTOR
        if at % PAGE + stored > PAGE:
            at = (at + PAGE - 1) // PAGE * PAGE
        if len(out) < at + stored:
            out.extend(bytes(at + stored - len(out)))
        out[at:at + len(packed)] = packed
        rows[key] = (len(raw) // SECTOR, (len(packed) + 3) // 4 * 4, at)
        at += stored
    end = max(at, max(r[2] + r[0] * SECTOR for r in rows.values()), at + 65536)
    end = (end + PAGE - 1) // PAGE * PAGE
    out.extend(bytes(end - len(out)))
    table = b''.join(ROW.pack(first, n, *rows[(first, n)]) for first, n in sorted(rows))
    out[index_at:index_at + len(table)] = table
    descriptor = b'MSSTRP01' + struct.pack('<4I', index_at, count, zlib.crc32(table), len(out))
    header[STRIP_AT:STRIP_AT + len(descriptor)] = descriptor
    struct.pack_into('<I', header, 20, 0)
    struct.pack_into('<I', header, 20, zlib.crc32(header))
    out[:HEAD] = header

    # verify every stream against its parts
    for (first, n), (pages, stream, where) in rows.items():
        stored = (stream + SECTOR - 1) // SECTOR * SECTOR
        require(where % PAGE + stored <= PAGE and where + pages * SECTOR <= len(out), 'strip placement')
        block = bytes(out[where:where + stored])
        decoder = zlib.decompressobj()
        decoded = decoder.decompress(block[:stream], pages * SECTOR + 1)
        expect = b''.join(bytes(data[base + parts[p][0]:base + parts[p][0] + parts[p][3]]) for p in range(first, first + n))
        require(decoder.eof and decoded == expect and not any(block[stream:]), f'strip {first} differs')
    a.output.parent.mkdir(parents=True, exist_ok=True)
    a.output.write_bytes(out)
    raw_total = sum(len(r) for r, _ in strips.values()); packed_total = sum(len(p) for _, p in strips.values())
    sizes = sorted(len(r) for r, _ in strips.values())
    report = {'strips': count, 'background_parts_recorded': len(seen), 'parts_without_source': unowned,
              'parts_with_several_sources': ambiguous, 'sources_marked': len(first_tick),
              'raw_bytes': raw_total, 'zlib_bytes': packed_total,
              'raw_median': sizes[len(sizes) // 2] if sizes else 0, 'raw_max': sizes[-1] if sizes else 0,
              'table_at': index_at, 'payload_at': payload, 'file_bytes': len(out),
              'appended_bytes': len(out) - len(data)}
    if a.report:
        a.report.write_text(json.dumps(report, indent=1) + '\n', encoding='utf-8')
    print(json.dumps(report, indent=1))


if __name__ == '__main__':
    main()
