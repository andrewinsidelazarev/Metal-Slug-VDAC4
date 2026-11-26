"""Re-lay native object graphics of MSLUG.DAT (MSZIP002/003, strips kept) by co-visibility per frame.

k21 (2026-11-26): the card DAT (sha256 2ea21dba...) = this tool on k15 dat_strips (9e37d13c...) with the record
logs of a MS_GFX_RECORD=1 build (rec21 calplay mission 1 + k15 rec3 + rec2a):
  relay_covisible.py <dat_strips> <out> rec21.txt rec3.log rec2a.log --bucket 120 --threshold 0.1 --sub 16384
Board k21j: bank loads per 5 s window 116 -> 47, render mean 42.8 -> 52.4 fps (other stretches of play).

Pieces drawn in the same frames go into the same 8 KiB sub-bank, so a frame touches fewer RAM_G units and
the set of units a scene cycles through (the mission 1 boss) fits the texture pool.

Plan: every clean bank (only movable pieces) holding a piece the records draw from a bank (not via a strip)
is re-laid. Recorded pieces are taken in order of first appearance; each sub-bank starts with the earliest
unplaced piece and is filled with the pieces whose frame sets overlap the sub-bank's best (Jaccard), as long as
the overlap is worth it; the holes are then filled with the pieces the records never draw (their old order).

usage: relay_covisible.py <source DAT> <output DAT|-> <record.log>... [--sub 8192] [--threshold 0.2] [--eval rec.log...]
"""
import argparse, hashlib, json, struct, sys, time, zlib
from collections import defaultdict
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent))
from gfx_cache_model import Dat, frames_of, simulate

BANK, PAGE, SECTOR, HEAD, DIRECTORY = 32768, 16384, 512, 2048, 1280
PART = struct.Struct('<IIIHBB')


def require(ok, message):
    if not ok:
        raise SystemExit('relay: ' + message)


def section(header, slot):
    return struct.unpack_from('<16s4I', header, 1024 if slot == 14 else 64 + slot * 32)


def movable_banks(dat, data_reader):
    """clean bank numbers (section-relative), sizes {rel offset: bytes}, by_bank"""
    h = dat.h; base = dat.base; header = dat.header
    parts = dat.parts
    limit = min(h[24], h[25])
    sizes = {}
    for p in parts:
        require(sizes.setdefault(p[0], p[3]) == p[3], 'one offset with two sizes')
    protected = {p[0] for p in parts[h[14]:]}
    _, zoom, zoom_size, _, _ = section(header, 14)
    footer = zoom + zoom_size - 24
    tag, osize, ocrc, ocount, oflags = struct.unpack_from('<8s4I', data_reader(footer, 24))
    require(tag == b'MSOPAC01' and not oflags, 'opacity metadata')
    for at, _, _, _ in struct.iter_unpack('<IHHI', data_reader(footer - osize, ocount * 12)):
        protected.add(at - base)
    fixed = set()
    for at, tag, cap in ((512, b'MSWARM01', 48), (768, b'MSNEXT01', 3)):
        if header[at:at + 8] == tag:
            count, = struct.unpack_from('<I', header, at + 8)
            fixed.update((x - base) // BANK for x in struct.unpack_from(f'<{count}I', header, at + 12))
    if header[832:840] == b'MSDEMO01':
        count, = struct.unpack_from('<I', header, 840)
        for i in range(count):
            off, = struct.unpack_from('<I', header, 852 + i * 8); fixed.add(off // BANK)
    require(not any(header[1104:1112]), 'transition table present')
    tiles = data_reader(base + h[29], 4096) if h[30] == BANK else b''
    tile_units = {t // BANK for t, in struct.iter_unpack('<I', tiles) if t != 0xffffffff}

    def movable(at):
        return at not in protected and h[8] <= at and at + sizes[at] <= limit and at // BANK not in fixed
    by_bank = defaultdict(list)
    for at in sizes:
        require(at % SECTOR == 0 and sizes[at] % SECTOR == 0 and at % BANK + sizes[at] <= BANK, 'piece alignment')
        by_bank[at // BANK].append(at)
    clean = {b for b, items in by_bank.items() if all(movable(at) for at in items) and b not in tile_units}
    return clean, sizes, by_bank


def usage(dat, frames, bucket=1):
    """{rel offset: bitset of frame buckets} of pieces drawn from banks, first frame index"""
    sig = defaultdict(int); first = {}
    for i, (tick, f) in enumerate(frames):
        bit = 1 << (i // bucket)
        for off, size in f.items():
            if (size & 0x8000) and off in dat.owner_strip:
                continue
            rel = off - dat.base
            sig[rel] |= bit
            first.setdefault(rel, i)
    return sig, first


def plan(dat, clean, sizes, by_bank, sig, first, SUB, threshold, window=800):
    chosen = sorted(b for b in clean if any(at in sig for at in by_bank[b]))
    pool = [at for b in chosen for at in sorted(by_bank[b])]
    seen = sorted((at for at in pool if at in sig), key=lambda at: (first[at], at))
    rest = [at for at in pool if at not in sig]
    bins = [b * BANK + s * SUB for b in chosen for s in range(BANK // SUB)]
    capacity = len(bins) * SUB; total = sum(sizes[at] for at in pool)
    pop = {at: sig[at].bit_count() for at in seen}
    placement = {}; fill = {}
    order = list(seen); pos = 0; placed = set()
    bi = 0
    holes = 0; slack = capacity - total
    t = time.time()
    while pos < len(order) and bi < len(bins):
        while pos < len(order) and order[pos] in placed:
            pos += 1
        if pos >= len(order):
            break
        start = bins[bi]; bi += 1
        seed = order[pos]; used = sizes[seed]; placement[seed] = start; placed.add(seed)
        bsig = sig[seed]; bpop = pop[seed]
        cands = []
        k = pos + 1
        while len(cands) < window and k < len(order):
            if order[k] not in placed:
                cands.append(order[k])
            k += 1
        while used < SUB:
            best = None; bs = -1.0
            for at in cands:
                if at in placed or sizes[at] > SUB - used:
                    continue
                inter = (sig[at] & bsig).bit_count()
                if not inter:
                    continue
                s = inter / (pop[at] + bpop - inter)
                if s > bs:
                    bs = s; best = at
            if best is None or (bs < threshold and holes + (SUB - used) <= slack):
                break
            placement[best] = start + used; used += sizes[best]; placed.add(best)
            bsig |= sig[best]; bpop = bsig.bit_count()
        holes += SUB - used
        fill[start] = used
    require(pos >= len(order) or all(at in placed for at in order), f'recorded pieces left: bins ran out ({bi}/{len(bins)})')
    # holes: never-drawn pieces in old order, first fit; then unused bins
    for start in bins[bi:]:
        fill[start] = 0
    # never-drawn pieces keep their old order: first sequentially into the empty bins, then into holes
    left = []
    queue = list(rest); cursor = 0; done = set()
    for start in bins[bi:]:
        used = 0
        while used < SUB:
            pick = None
            for k in range(cursor, min(len(queue), cursor + 4000)):
                at = queue[k]
                if at not in done and sizes[at] <= SUB - used:
                    pick = at; break
            if pick is None:
                break
            placement[pick] = start + used; used += sizes[pick]; done.add(pick)
            while cursor < len(queue) and queue[cursor] in done:
                cursor += 1
        fill[start] = used
    free = sorted(fill.items())
    for at in queue:
        if at in done:
            continue
        n = sizes[at]; ok = False
        for j, (start, used) in enumerate(free):
            if SUB - used >= n:
                placement[at] = start + used; free[j] = (start, used + n); ok = True
                break
        if not ok:
            left.append(at)
    require(not left, f'{len(left)} pieces do not fit back')
    seen_bytes = sum(sizes[at] for at in seen)
    print(f'plan: seen {len(seen)} pieces {seen_bytes//1024} KiB in {bi} bins, rest {len(rest)} pieces '
          f'{(total-seen_bytes)//1024} KiB, capacity {capacity//1024} KiB, holes after seen {holes//1024} KiB, '
          f'rest into holes {len(rest)-len(done)}')
    return chosen, placement, time.time() - t


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('source', type=Path); ap.add_argument('output')
    ap.add_argument('records', nargs='+', type=Path)
    ap.add_argument('--sub', type=int, default=8192); ap.add_argument('--threshold', type=float, default=0.2)
    ap.add_argument('--window', type=int, default=800); ap.add_argument('--bucket', type=int, default=1)
    ap.add_argument('--eval', nargs='*', type=Path, default=[])
    ap.add_argument('--eval-from', type=int, default=0); ap.add_argument('--eval-to', type=int, default=1 << 30)
    ap.add_argument('--report', type=Path); ap.add_argument('--layout-out', type=Path)
    a = ap.parse_args()
    SUB = a.sub
    dat = Dat(a.source)
    fh = open(a.source, 'rb')
    def reader(at, n):
        fh.seek(at); return fh.read(n)
    clean, sizes, by_bank = movable_banks(dat, reader)
    frames = frames_of(a.records)
    sig, first = usage(dat, frames, a.bucket)
    chosen, placement, secs = plan(dat, clean, sizes, by_bank, sig, first, SUB, a.threshold, a.window)
    moves = {dat.base + o: dat.base + n for o, n in placement.items() if o != n}
    require(SUB in (8192, 16384), 'the loader reads 8 or 16 KiB sub-banks only')
    new_split = set(dat.split) | {dat.base + b * BANK for b in chosen}
    if a.layout_out:
        a.layout_out.write_text(json.dumps({'sub': SUB, 'moves': {str(k): v for k, v in moves.items()}, 'split': sorted(new_split)}))
    print(f'plan: {len(chosen)} banks re-laid, {len(placement)} pieces, {len(moves)} moved, {secs:.1f} s', flush=True)
    ev = frames_of(a.eval, a.eval_from, a.eval_to) if a.eval else frames
    before, bl, bk = simulate(dat, ev, lambda o, bg: dat.unit(o, bg), label='before')
    after, al, ak = simulate(dat, ev, lambda o, bg: dat.unit(o, bg, moves, new_split, SUB), label='after ')
    for x, y in zip(before, after):
        if x[1] or y[1]:
            print(f'w{x[0]:3d} loads {x[1]:4d} -> {y[1]:4d}  KiB {x[2]:6d} -> {y[2]:6d}  frameKiB {x[4]:5.0f} -> {y[4]:5.0f}  units {x[5]:5.1f} -> {y[5]:5.1f}  link {x[6]:5.0f} -> {y[6]:5.0f} ms')
    if a.output == '-':
        return
    write(a, dat, sizes, chosen, placement, new_split, SUB)


def write(a, dat, sizes, chosen, placement, split_keys, SUB):
    data = bytearray(a.source.read_bytes())
    header = bytearray(data[:HEAD])
    base = dat.base; h = dat.h
    name, _, length, _, _ = section(header, 9)
    parts_at = base + h[7]; part_count = h[5]
    parts = [list(PART.unpack_from(data, parts_at + i * PART.size)) for i in range(part_count)]
    moves = {o: n for o, n in placement.items() if o != n}
    original = bytes(data[base:base + length])
    for b in chosen:
        data[base + b * BANK:base + (b + 1) * BANK] = bytes(BANK)
    for old, new in placement.items():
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
    _, hot, hot_size, _, _ = section(header, 11)
    _, idx, idx_size, _, _ = section(header, 12)
    require(idx_size % 4 == 0 and idx_size // 4 * SECTOR == hot_size, 'HOT index')
    for i, (sector,) in enumerate(struct.iter_unpack('<I', bytes(view[idx:idx + idx_size]))):
        at = sector * SECTOR
        if base <= at < base + length:
            data[hot + i * SECTOR:hot + (i + 1) * SECTOR] = view[at:at + SECTOR]
        require(view[hot + i * SECTOR:hot + (i + 1) * SECTOR] == view[at:at + SECTOR], 'HOT sector differs')
    struct.pack_into('<I', header, 64 + 11 * 32 + 24, zlib.crc32(view[hot:hot + hot_size]))

    # packed streams
    _, zoom, zoom_size, _, _ = section(header, 14)
    raw_end = (zoom + zoom_size + HEAD - 1) // HEAD * HEAD
    dcrc, g0, n0, g1, n1, found = struct.unpack_from('<6I', header, DIRECTORY + 8)
    index_at = (raw_end + PAGE - 1) // PAGE * PAGE
    payload = index_at + PAGE
    require(header[24:32] == b'MSHQ640B', 'HQ tail descriptor')
    packed_end, = struct.unpack_from('<I', header, 32)
    keys = dat.keys; rows = len(keys)
    old_sub = dat.sub; old_per = BANK // old_sub
    table_old = bytes(view[index_at:index_at + PAGE])
    old_rows = list(struct.iter_unpack('<HH', table_old[:rows * 4]))
    splits_old = found >> 16 if dat.sub < BANK else 0
    old_split_rows = list(struct.iter_unpack('<HH', table_old[rows * 4:rows * 4 + splits_old * old_per * 4]))
    require(zlib.crc32(table_old[:(rows + splits_old * old_per) * 4]) == dcrc, 'packed index CRC')
    attack_pages = 0
    if header[DIRECTORY + 32:DIRECTORY + 40] == b'MSATK002':
        attack_pages = (struct.unpack_from('<I', header, DIRECTORY + 40)[0] + 15) // 16
    total_pages = (packed_end - payload) // PAGE
    changed = {base + b * BANK for b in chosen}
    if old_sub != SUB:      # kept split banks are cut again at the new size (their pieces stay)
        changed |= split_keys
    streams = {}
    occupied_sub = {(base + moves.get(old, old)) // SUB for old in sizes}
    for k, (sector, size) in zip(keys, old_rows):
        if k in changed:
            for s in range(0, BANK, SUB):
                if (k + s) // SUB in occupied_sub:
                    packed = zlib.compress(bytes(view[k + s:k + s + SUB]), 9)
                    require((len(packed) + SECTOR - 1) // SECTOR * SECTOR <= PAGE, 'stream exceeds an Evo page')
                    streams[(k + s, SUB)] = packed
        elif size == 0xFFFF:
            require(old_sub == SUB, 'kept split bank of another sub size')
            for j in range(old_per):
                sec, n = old_split_rows[sector * old_per + j]
                if n:
                    at = payload + sec * SECTOR
                    streams[(k + j * old_sub, old_sub)] = bytes(view[at:at + n])
        elif size:
            at = payload + sector * SECTOR
            streams[(k, BANK)] = bytes(view[at:at + size])
    relaid = sorted(key for key in streams if key[0] - key[0] % BANK in changed)
    others = sorted((key for key in streams if key[0] - key[0] % BANK not in changed), key=lambda key: -len(streams[key]))
    pages = [bytearray(PAGE) for _ in range(total_pages - attack_pages)]
    fills = [0] * len(pages); records = {}; top = 0
    def put(key, p):
        packed = streams[key]; stored = (len(packed) + SECTOR - 1) // SECTOR * SECTOR
        at = fills[p]; pages[p][at:at + len(packed)] = packed
        records[key] = (((attack_pages + p) * PAGE + at) // SECTOR, (len(packed) + 3) // 4 * 4); fills[p] += stored
    # re-laid streams in placement order (first appearance): streams used together share Evo pages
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
    if top < len(pages):
        key = max(records, key=lambda r: records[r][0])
        sector, size = records[key]
        p_old = sector * SECTOR // PAGE - attack_pages; at_old = sector * SECTOR % PAGE
        packed = streams[key]; stored = (len(packed) + SECTOR - 1) // SECTOR * SECTOR
        pages[p_old][at_old:at_old + stored] = bytes(stored); fills[p_old] -= stored
        p = len(pages) - 1; pages[p][0:len(packed)] = packed; fills[p] = stored
        records[key] = ((attack_pages + p) * PAGE // SECTOR, size)
    rows_out = []; split_rows = []
    per = BANK // SUB
    for k in keys:
        if k in split_keys:
            rows_out.append((len(split_rows) // per, 0xFFFF))
            split_rows.extend(records.get((k + s, SUB), (0, 0)) for s in range(0, BANK, SUB))
        else:
            rows_out.append(records.get((k, BANK), (0, 0)))
    new_table = b''.join(struct.pack('<HH', *r) for r in rows_out + split_rows)
    require(len(new_table) <= PAGE, 'packed index exceeds its page')
    splits = len(split_rows) // per
    require(splits < 0x10000 and len(records) < 0x10000, 'index counts')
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
    # verify
    for (k, raw), (sector, size) in records.items():
        at = payload + sector * SECTOR
        block = bytes(view[at:at + (size + SECTOR - 1) // SECTOR * SECTOR])
        require(at % PAGE + len(block) <= PAGE, 'stream crosses an Evo page')
        decoder = zlib.decompressobj()
        decoded = decoder.decompress(block[:size], raw + 1)
        require(decoder.eof and decoded == bytes(view[k:k + raw]) and not any(block[size:]), f'bank differs at {k:#x}')
    for old, size in sizes.items():
        n = base + moves.get(old, old)
        k = n - (n - base) % BANK
        u = SUB if k in split_keys else BANK
        require((n - base) % u + size <= u, f'piece {n:#x} crosses its unit')
        if k in split_keys or k in changed:
            require((n - (n - base) % u, u) in records, f'piece {n:#x} has no stream')
    # strips: every row must still decode to its parts (part bytes are unchanged, rows untouched)
    if header[720:728] == b'MSSTRP01':
        sidx, count, scrc, send = struct.unpack_from('<4I', header, 728)
        require(send == len(data), 'strip descriptor file size')
        new_parts = [PART.unpack_from(data, parts_at + i * PART.size) for i in range(part_count)]
        for first_p, n, pg, stream, at in struct.iter_unpack('<HHHHI', bytes(view[sidx:sidx + count * 12])):
            d = zlib.decompressobj().decompress(bytes(view[at:at + stream]), pg * 512 + 1)
            expect = b''.join(bytes(view[base + new_parts[p][0]:base + new_parts[p][0] + new_parts[p][3]]) for p in range(first_p, first_p + n))
            require(d == expect, f'strip {first_p} differs')
    Path(a.output).parent.mkdir(parents=True, exist_ok=True)
    Path(a.output).write_bytes(data)
    stats = {'sub_bank': SUB, 'banks_relaid': len(chosen), 'pieces_moved': len(moves), 'bytes': len(data),
             'sha256': hashlib.sha256(data).hexdigest(), 'ngpu_crc': f'{new_ngpu_crc:08X}',
             'packed_streams': len(records), 'split_banks': splits, 'packed_pages_used': top,
             'packed_pages': len(pages), 'streams_recompressed': len(relaid)}
    print(json.dumps(stats, indent=1))
    if a.report:
        a.report.write_text(json.dumps(stats, indent=1) + '\n')


if __name__ == '__main__':
    main()
