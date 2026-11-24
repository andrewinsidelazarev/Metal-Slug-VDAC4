"""Re-lay native object graphics of a packed MSLUG.DAT so that pieces drawn together share banks.

Why: a gameplay frame draws ~160 KB of pieces spread over ~45 of the 83 banks RAM_G can hold, so banks are
evicted and reloaded all the time (64% of loads). Pieces keep their bytes and sizes; only their place in the
NGPU section changes. Recorded frames come from a record build (MS_GFX_RECORD=1, emulator log lines
"MS GD <tick> +offset/bytes ... -offset").

Steps: (1) choose the banks to re-lay: every bank that holds a recorded piece and has no pinned piece;
(2) refill them: recorded pieces ordered by when they appear and disappear, then the rest; (3) update the part
table, checksums and the HOT copies; (4) rebuild the zlib streams of the changed banks inside the same packed
area; (5) verify every piece and every stream.

--sub-bank 8192: the re-laid banks are cut into 8 KiB sub-banks, each its own zlib stream (index MSZIP003). A load
writes only 8 KiB into RAM_G: on the board the INFLATE output goes BL616 -> FPGA over SPI 20 MHz (~12.5 ms per
32 KiB), so load time follows the output size, and a frame needs only a fraction of each 32 KiB bank.

usage: repack_covisible.py <source MSLUG.DAT> <output MSLUG.DAT> <record.log>... [--report file.json] [--sub-bank 8192]
"""
import argparse
import hashlib
import json
import re
import struct
import zlib
from collections import defaultdict
from pathlib import Path

BANK, PAGE, SECTOR, HEAD, DIRECTORY = 32768, 16384, 512, 2048, 1280
PART = struct.Struct('<IIIHBB')


def require(ok, message):
    if not ok:
        raise SystemExit('repack: ' + message)


def section(header, slot):
    return struct.unpack_from('<16s4I', header, 1024 if slot == 14 else 64 + slot * 32)


def recorded_frames(paths):
    """[(tick, {absolute file offset: bytes})] of every recorded frame, runs concatenated."""
    frames = []
    for path in paths:
        cur = {}; tick = None; shift = (frames[-1][0] + 1000) if frames else 0
        for line in open(path, encoding='utf-8', errors='replace'):
            m = re.search(r'MS GD (\d+)(.*)', line)
            if not m:
                continue
            t = int(m[1]) + shift
            if tick is not None and t != tick:
                frames.append((tick, dict(cur)))
            tick = t
            for tok in m[2].split():
                if tok[0] == '+':
                    off, size = tok[1:].split('/'); cur[int(off, 16)] = int(size, 16)
                elif tok[0] == '-':
                    cur.pop(int(tok[1:], 16), None)
        if tick is not None:
            frames.append((tick, dict(cur)))
    return frames


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('source', type=Path); ap.add_argument('output', type=Path)
    ap.add_argument('records', nargs='+', type=Path); ap.add_argument('--report', type=Path)
    ap.add_argument('--plan-only', action='store_true', help='print the plan statistics, write nothing')
    ap.add_argument('--moves', type=Path, help='write the planned moves {old absolute offset: new}')
    ap.add_argument('--sub-bank', type=int, default=0, help='cut re-laid banks into sub-banks of this size (8192)')
    a = ap.parse_args()
    SUB = a.sub_bank or BANK
    require(SUB in (BANK, 16384, 8192, 4096), 'sub-bank size')
    require(a.source.resolve() != a.output.resolve(), 'source and output coincide')
    data = bytearray(a.source.read_bytes())
    header = bytearray(data[:HEAD])
    magic, version, head_size, sections, crc = struct.unpack_from('<8s4I', header)
    probe = bytearray(header); struct.pack_into('<I', probe, 20, 0)
    require((magic, version, head_size, sections) == (b'MSVDAC4\0', 5, HEAD, 15) and zlib.crc32(probe) == crc,
            'not a v5 game DAT or header CRC')
    require(header[DIRECTORY:DIRECTORY + 8] == b'MSZIP002', 'expected a DAT with the dense packed-bank index')

    name, base, length, ngpu_crc, _ = section(header, 9)
    require(name.rstrip(b'\0') == b'NGPU' and data[base:base + 8] == b'MSOBJDM4', 'NGPU section')
    h = struct.unpack_from('<32I', data, base)
    require(h[23] == BANK and h[9] == length, 'banked P8 catalog')
    parts_at = base + h[7]; part_count = h[5]
    parts = [list(PART.unpack_from(data, parts_at + i * PART.size)) for i in range(part_count)]
    limit = min(h[24], h[25])
    sizes = {}
    for at, _, _, size, _, _ in parts:
        require(sizes.setdefault(at, size) == size, 'one offset with two sizes')
    _, hot, hot_size, _, _ = section(header, 11)
    _, idx, idx_size, _, _ = section(header, 12)
    zname, zoom, zoom_size, _, _ = section(header, 14)
    raw_end = (zoom + zoom_size + HEAD - 1) // HEAD * HEAD

    # pinned pieces and banks
    protected = {p[0] for p in parts[h[14]:]}
    footer = zoom + zoom_size - 24
    tag, osize, ocrc, ocount, oflags = struct.unpack_from('<8s4I', data, footer)
    require(tag == b'MSOPAC01' and not oflags, 'opacity metadata')
    for at, _, _, _ in struct.iter_unpack('<IHHI', data[footer - osize:footer - osize + ocount * 12]):
        protected.add(at - base)
    fixed = set()
    for at, tag, cap in ((512, b'MSWARM01', 48), (768, b'MSNEXT01', 3)):
        if header[at:at + 8] == tag:
            count, = struct.unpack_from('<I', header, at + 8)
            require(count <= cap, 'warm plan')
            fixed.update((x - base) // BANK for x in struct.unpack_from(f'<{count}I', header, at + 12))
    require(not any(header[1104:1112]), 'transition table present: its banks would need pinning too')

    tiles = bytes(data[base + h[29]:base + h[29] + 4096]) if h[30] == BANK else b''
    tile_units = {t // BANK for t, in struct.iter_unpack('<I', tiles) if t != 0xffffffff}

    def movable(at):
        return at not in protected and h[8] <= at and at + sizes[at] <= limit and at // BANK not in fixed

    by_bank = defaultdict(list)
    for at in sizes:
        require(at % SECTOR == 0 and sizes[at] % SECTOR == 0 and at % BANK + sizes[at] <= BANK, 'piece alignment')
        by_bank[at // BANK].append(at)
    clean = {b for b, items in by_bank.items() if all(movable(at) for at in items) and b not in tile_units}
    require(max(sizes.values()) <= SUB, 'a piece is larger than a sub-bank')

    # recorded use
    frames = recorded_frames(a.records)
    first = {}; last = {}
    for tick, f in frames:
        for off in f:
            rel = off - base
            if rel in sizes:
                first.setdefault(rel, tick); last[rel] = tick
    chosen = sorted(b for b in clean if any(at in first for at in by_bank[b]))
    pool = [at for b in chosen for at in sorted(by_bank[b])]
    seen = [at for at in pool if at in first]
    rest = [at for at in pool if at not in first]
    seen.sort(key=lambda at: (first[at] // 30, last[at] // 30, at))

    # refill the chosen banks: recorded pieces in order; gaps at bank ends are filled with other pieces that fit
    moves = {}
    queue = seen + rest
    placed = set()
    cursor = 0
    bins = [b * BANK + s * SUB for b in chosen for s in range(BANK // SUB)]
    for start in bins:
        used = 0
        while used < SUB:
            pick = None
            # the next unplaced piece in order if it fits, otherwise the first later one that fits
            for k in range(cursor, len(queue)):
                at = queue[k]
                if at in placed:
                    continue
                if sizes[at] <= SUB - used:
                    pick = at
                    break
                if k - cursor > 4000:
                    break
            if pick is None:
                break
            moves[pick] = start + used; used += sizes[pick]; placed.add(pick)
            while cursor < len(queue) and queue[cursor] in placed:
                cursor += 1
    left = [at for at in queue if at not in placed]
    require(not left, f'{len(left)} pieces do not fit back into the chosen banks')
    placement = dict(moves)            # every piece of the chosen banks -> its new offset
    moves = {old: new for old, new in moves.items() if old != new}

    split_units = set(chosen) if SUB < BANK else set()
    def unit_size(o):
        return SUB if o // BANK in split_units else BANK
    def banks_of(frame_offsets, mapping):
        return {(m := mapping.get(o, o)) - m % unit_size(m) for o in frame_offsets}
    before = after = 0; n = 0
    for tick, f in frames:
        rel = [o - base for o in f if o - base in sizes]
        if rel:
            before += len(banks_of(rel, {})); after += len(banks_of(rel, moves)); n += 1
    stats = {'sub_bank': SUB, 'pieces': len(sizes), 'banks_with_pieces': len(by_bank), 'clean_banks': len(clean),
             'recorded_pieces': len(first), 'banks_relaid': len(chosen), 'pieces_moved': len(moves),
             'recorded_frames': n, 'object_banks_per_frame_before': round(before / max(n, 1), 1),
             'object_banks_per_frame_after': round(after / max(n, 1), 1)}
    print(json.dumps(stats, indent=1))
    if a.moves:
        a.moves.write_text(json.dumps({str(base + o): base + n for o, n in moves.items()}))
    if a.plan_only:
        return

    # (3) move the bytes, update the part table and checksums
    original = bytes(data[base:base + length])
    for b in chosen:
        data[base + b * BANK:base + (b + 1) * BANK] = bytes(BANK)
    for old, new in placement.items():
        data[base + new:base + new + sizes[old]] = original[old:old + sizes[old]]
    for old, new in moves.items():
        data[base + new:base + new + sizes[old]] = original[old:old + sizes[old]]
    for i, p in enumerate(parts):
        new = moves.get(p[0], p[0])
        if new != p[0]:
            struct.pack_into('<I', data, parts_at + i * PART.size, new)
        require(data[base + new:base + new + p[3]] == original[p[0]:p[0] + p[3]], 'piece payload changed')
    occupied = set()
    for old, size in sizes.items():
        new = moves.get(old, old)
        cells = range(new // SECTOR, (new + size) // SECTOR)
        require(occupied.isdisjoint(cells), 'pieces overlap'); occupied.update(cells)
    view = memoryview(data)
    struct.pack_into('<I', data, base + 44, zlib.crc32(view[parts_at:parts_at + part_count * PART.size]))
    new_ngpu_crc = zlib.crc32(view[base:base + length])
    struct.pack_into('<I', header, 64 + 9 * 32 + 24, new_ngpu_crc)
    require(idx_size % 4 == 0 and idx_size // 4 * SECTOR == hot_size, 'HOT index')
    for i, (sector,) in enumerate(struct.iter_unpack('<I', bytes(view[idx:idx + idx_size]))):
        at = sector * SECTOR
        if base <= at < base + length:
            data[hot + i * SECTOR:hot + (i + 1) * SECTOR] = view[at:at + SECTOR]
        require(view[hot + i * SECTOR:hot + (i + 1) * SECTOR] == view[at:at + SECTOR], 'HOT sector differs from its source')
    struct.pack_into('<I', header, 64 + 11 * 32 + 24, zlib.crc32(view[hot:hot + hot_size]))

    # (4) packed streams: same area, changed banks recompressed
    dcrc, g0, n0, g1, n1, found = struct.unpack_from('<6I', header, DIRECTORY + 8)
    index_at = (raw_end + PAGE - 1) // PAGE * PAGE
    payload = index_at + PAGE
    require(header[24:32] == b'MSHQ640B', 'expected the HQ tail descriptor that bounds the packed area')
    packed_end, = struct.unpack_from('<I', header, 32)
    rows = n0 + n1
    table = bytes(view[index_at:index_at + rows * 4])
    require(zlib.crc32(table) == dcrc, 'packed index CRC')
    keys = [g0 + i * BANK for i in range(n0)] + [g1 + i * BANK for i in range(n1)]
    attack_pages = 0
    if header[DIRECTORY + 32:DIRECTORY + 40] == b'MSATK002':
        attack_pages = (struct.unpack_from('<I', header, DIRECTORY + 40)[0] + 15) // 16
    total_pages = (packed_end - payload) // PAGE
    require((packed_end - payload) % PAGE == 0 and total_pages > attack_pages, 'packed area extent')
    changed = {base + b * BANK for b in chosen}
    old_entries = dict(zip(keys, struct.iter_unpack('<HH', table)))
    # Streams by (file offset, raw bytes): a whole bank, or one sub-bank of a re-laid bank.
    streams = {}
    occupied_sub = {(base + new) // SUB for old, new in placement.items()}
    for k in keys:
        sector, size = old_entries[k]
        if k in changed:
            for s in range(0, BANK, SUB):
                if (k + s) // SUB in occupied_sub:
                    packed = zlib.compress(bytes(view[k + s:k + s + SUB]), 9)
                    require((len(packed) + SECTOR - 1) // SECTOR * SECTOR <= PAGE, 'a stream exceeds an Evo page')
                    streams[(k + s, SUB)] = packed
        elif size:
            at = payload + sector * SECTOR
            streams[(k, BANK)] = bytes(view[at:at + size])
    # Re-laid banks first, in file order on consecutive pages: streams used together share Evo pages (one SD
    # read warms them all). Then every other stream, largest first, into the fullest page it fits.
    relaid = sorted(key for key in streams if key[0] - key[0] % BANK in changed)
    others = sorted((key for key in streams if key[0] - key[0] % BANK not in changed), key=lambda key: -len(streams[key]))
    pages = [bytearray(PAGE) for _ in range(total_pages - attack_pages)]
    fills = [0] * len(pages); records = {}; top = 0
    def put(key, p):
        packed = streams[key]; stored = (len(packed) + SECTOR - 1) // SECTOR * SECTOR
        at = fills[p]; pages[p][at:at + len(packed)] = packed
        records[key] = (((attack_pages + p) * PAGE + at) // SECTOR, (len(packed) + 3) // 4 * 4); fills[p] += stored
    for key in relaid:
        stored = (len(streams[key]) + SECTOR - 1) // SECTOR * SECTOR
        if top and fills[top - 1] + stored <= PAGE:
            put(key, top - 1)
        else:
            require(top < len(pages), 'packed area too small for the re-laid banks'); put(key, top); top += 1
    for key in others:
        stored = (len(streams[key]) + SECTOR - 1) // SECTOR * SECTOR
        best = None
        for q in range(len(pages)):
            room = PAGE - fills[q]
            if room >= stored and (best is None or room < PAGE - fills[best]):
                best = q
                if room == stored:
                    break
        require(best is not None, 'streams no longer fit the packed area')
        put(key, best)
    top = max(q for q in range(len(pages)) if fills[q]) + 1
    if top < len(pages):        # the loader wants the area used up to its last page
        key = max(records, key=lambda r: records[r][0])
        sector, size = records[key]
        p_old = sector * SECTOR // PAGE - attack_pages; at_old = sector * SECTOR % PAGE
        packed = streams[key]; stored = (len(packed) + SECTOR - 1) // SECTOR * SECTOR
        pages[p_old][at_old:at_old + stored] = bytes(stored); fills[p_old] -= stored
        p = len(pages) - 1; pages[p][0:len(packed)] = packed; fills[p] = stored
        records[key] = ((attack_pages + p) * PAGE // SECTOR, size)
    # MSZIP002: one (sector, stream bytes) row per 32 KiB bank. MSZIP003 adds split banks: their row is
    # (split number, 0xFFFF) and the split table after the rows holds BANK // SUB rows per split bank.
    rows_out = []; split_rows = []
    for k in keys:
        if k in changed and SUB < BANK:
            rows_out.append((len(split_rows) // (BANK // SUB), 0xFFFF))
            split_rows.extend(records.get((k + s, SUB), (0, 0)) for s in range(0, BANK, SUB))
        else:
            rows_out.append(records.get((k, BANK), (0, 0)))
    new_table = b''.join(struct.pack('<HH', *r) for r in rows_out + split_rows)
    require(len(new_table) <= PAGE, 'packed index exceeds its page')
    splits = len(split_rows) // (BANK // SUB) if SUB < BANK else 0
    require(splits < 0x10000 and len(records) < 0x10000, 'index counts')
    if SUB < BANK:
        require(SUB in (8192, 16384), 'the loader reads 8 or 16 KiB sub-banks only')
        header[DIRECTORY:DIRECTORY + 8] = b'MSZIP003' if SUB == 8192 else b'MSZIP004'
    struct.pack_into('<6I', header, DIRECTORY + 8, zlib.crc32(new_table), g0, n0, g1, n1, len(records) | splits << 16)
    data[index_at:index_at + PAGE] = new_table + bytes(PAGE - len(new_table))
    at = payload + attack_pages * PAGE
    for page in pages:
        data[at:at + PAGE] = page; at += PAGE
    require(at == packed_end, 'packed area end moved')
    struct.pack_into('<I', header, 20, 0)
    struct.pack_into('<I', header, 20, zlib.crc32(header))
    data[:HEAD] = header

    # (5) verify: every stream decodes to its bank or sub-bank, and no piece crosses its unit
    for (k, raw), (sector, size) in records.items():
        at = payload + sector * SECTOR
        block = bytes(view[at:at + (size + SECTOR - 1) // SECTOR * SECTOR])
        require(at % PAGE + len(block) <= PAGE, 'stream crosses an Evo page')
        decoder = zlib.decompressobj()
        decoded = decoder.decompress(block[:size], raw + 1)
        require(decoder.eof and decoded == bytes(view[k:k + raw]) and not any(block[size:]), f'bank differs at {k:#x}')
    for old, size in sizes.items():
        n = base + moves.get(old, old); u = unit_size(n - base)
        require(n % u + size <= u, f'piece {n:#x} crosses its {u}-byte bank')
        if u < BANK:
            require((n - n % u, u) in records, f'piece {n:#x} has no stream')
    a.output.parent.mkdir(parents=True, exist_ok=True)
    a.output.write_bytes(data)
    stats.update({'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'ngpu_crc': f'{new_ngpu_crc:08X}',
                  'packed_streams': len(records), 'split_banks': splits, 'packed_pages_used': top,
                  'packed_pages': len(pages), 'streams_recompressed': len(relaid)})
    print(json.dumps(stats, indent=1))
    if a.report:
        a.report.write_text(json.dumps(stats, indent=1) + '\n')


if __name__ == '__main__':
    main()
