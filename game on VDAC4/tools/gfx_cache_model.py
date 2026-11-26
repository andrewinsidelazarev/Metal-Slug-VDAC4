"""RAM_G bank-cache model of a packed MSLUG.DAT against recorded frames (MS GD lines of a record build).

Units: a background part whose source has a strip -> the strip; otherwise the 8 KiB sub-bank of a split bank,
or the whole 32 KiB bank. LRU over the 83-bank texture pool (pages of 512 bytes, fragmentation ignored).
Per 300-tick window: loads, KiB written into RAM_G, units and KiB a frame touches, and the board cost model
E6 ms = 7 + 0.18 per KiB of output per load.

usage: gfx_cache_model.py <DAT> <record.log>... [--moves moves.json --sub 8192] [--from T0 --to T1]
"""
import argparse, json, re, struct, zlib
from collections import OrderedDict, defaultdict

BANK, SUB8, PAGE, SECTOR, HEAD, DIRECTORY = 32768, 8192, 16384, 512, 2048, 1280
POOL = 83 * 32768


def section(header, slot):
    return struct.unpack_from('<16s4I', header, 1024 if slot == 14 else 64 + slot * 32)


class Dat:
    def __init__(self, path):
        f = open(path, 'rb'); header = f.read(HEAD); self.header = header
        name, base, length, _, _ = section(header, 9)
        f.seek(base); ng = f.read(64 * 1024)
        h = struct.unpack_from('<32I', ng); self.h = h; self.base = base; self.length = length
        def read(at, n):
            f.seek(at); return f.read(n)
        self.parts = [struct.unpack_from('<IIIHBB', read(base + h[7], h[5] * 16), i * 16) for i in range(h[5])]
        self.sources = [struct.unpack_from('<4I4H', read(base + h[6], h[4] * 24), i * 24) for i in range(h[4])]
        tag = header[DIRECTORY:DIRECTORY + 8]
        dcrc, g0, n0, g1, n1, found = struct.unpack_from('<6I', header, DIRECTORY + 8)
        self.keys = [g0 + i * BANK for i in range(n0)] + [g1 + i * BANK for i in range(n1)]
        _, hot, hot_size, _, _ = section(header, 11)
        _, zoom, zoom_size, _, _ = section(header, 14)
        raw_end = (zoom + zoom_size + HEAD - 1) // HEAD * HEAD
        index_at = (raw_end + PAGE - 1) // PAGE * PAGE
        rows = len(self.keys); splits = found >> 16 if tag in (b'MSZIP003', b'MSZIP004') else 0
        self.sub = 8192 if tag == b'MSZIP003' else 16384 if tag == b'MSZIP004' else BANK
        per = BANK // self.sub
        table = read(index_at, (rows + splits * per) * 4)
        self.rows = list(struct.iter_unpack('<HH', table[:rows * 4]))
        self.split_rows = list(struct.iter_unpack('<HH', table[rows * 4:]))
        self.split = {k for k, (s, n) in zip(self.keys, self.rows) if n == 0xFFFF}
        self.keyset = set(self.keys)
        # strips
        self.strip_of_source_first = {}
        if header[720:728] == b'MSSTRP01':
            sidx, count, _, _ = struct.unpack_from('<4I', header, 728)
            for first, n, pages, stream, at in struct.iter_unpack('<HHHHI', read(sidx, count * 12)):
                self.strip_of_source_first[(first, n)] = (at, pages * 512)
        self.owner_strip = {}
        for s in self.sources:
            st = self.strip_of_source_first.get((s[4], s[5]))
            if st:
                for p in range(s[4], s[4] + s[5]):
                    self.owner_strip.setdefault(base + self.parts[p][0], st)

    def unit(self, off, bg, moves=None, split=None, sub=None):
        if bg and off in self.owner_strip:
            return self.owner_strip[off]
        if moves:
            off = moves.get(off, off)
        split = self.split if split is None else split
        sub = sub or self.sub
        rel = off - self.base
        k = self.base + rel // BANK * BANK
        if k in split:
            return (k + (off - k) // sub * sub, sub)
        return (k, BANK)


def frames_of(paths, t0=0, t1=1 << 30):
    out = []
    for path in paths:
        cur = {}; tick = None; shift = (out[-1][0] + 1000) if out else 0
        for line in open(path, encoding='utf-8', errors='replace'):
            m = re.search(r'MS GD (\d+)(.*)', line)
            if not m:
                continue
            t = int(m[1])
            if tick is not None and t != tick:
                if t0 <= tick < t1:
                    out.append((tick + shift, dict(cur)))
            tick = t
            for tok in m[2].split():
                try:
                    if tok[0] == '+':
                        o, s = tok[1:].split('/'); cur[int(o, 16)] = int(s, 16)
                    elif tok[0] == '-':
                        cur.pop(int(tok[1:], 16), None)
                except ValueError:
                    pass
        if tick is not None and t0 <= tick < t1:
            out.append((tick + shift, dict(cur)))
    return out


def simulate(dat, frames, unit, window=300, pool=POOL, label='', quiet=False):
    lru = OrderedDict(); used = 0
    win = defaultdict(lambda: [0, 0, 0, 0, 0])   # loads, KiB loaded, frames, unit-KiB per frame sum, units sum
    tot_loads = tot_kb = 0; ever = set(); reloads = strip_loads = 0
    for tick, f in frames:
        units = {}
        for off, size in f.items():
            k, n = unit(off, bool(size & 0x8000))
            units[k] = n
        w = win[tick // window]; w[2] += 1; w[3] += sum(units.values()) // 1024; w[4] += len(units)
        for k in units:
            if k in lru:
                lru.move_to_end(k)
        for k, n in units.items():
            if k in lru:
                continue
            while used + n > pool and lru:
                old, m = next(iter(lru.items()))
                if old in units:
                    break
                lru.popitem(last=False); used -= m
            lru[k] = n; used += n
            w[0] += 1; w[1] += n // 1024; tot_loads += 1; tot_kb += n // 1024
            reloads += k in ever; ever.add(k); strip_loads += k >= dat.base + dat.length
    rows = []
    for k in sorted(win):
        l, kb, nf, ukb, un = win[k]
        ms = l * 7 + kb * 0.18
        rows.append((k, l, kb, nf, ukb / max(nf, 1), un / max(nf, 1), ms))
    if not quiet:
        print(f'{label} loads {tot_loads} (reloads {reloads}, strips {strip_loads}) KiB {tot_kb} board-model link {tot_loads*7+tot_kb*0.18:.0f} ms')
    return rows, tot_loads, tot_kb


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dat'); ap.add_argument('records', nargs='+')
    ap.add_argument('--moves'); ap.add_argument('--split'); ap.add_argument('--sub', type=int, default=0)
    ap.add_argument('--from', dest='t0', type=int, default=0); ap.add_argument('--to', dest='t1', type=int, default=1 << 30)
    ap.add_argument('--window', type=int, default=300)
    a = ap.parse_args()
    dat = Dat(a.dat)
    frames = frames_of(a.records, a.t0, a.t1)
    moves = split = None
    if a.moves:
        moves = {int(k): v for k, v in json.load(open(a.moves)).items()}
    if a.split:
        split = set(json.load(open(a.split)))
    rows, _, _ = simulate(dat, frames, lambda o, bg: dat.unit(o, bg, moves, split, a.sub or None), a.window)
    for k, l, kb, nf, ukb, un, ms in rows:
        print(f'w{k:3d} loads {l:4d} KiB {kb:6d} frames {nf:4d} frameKiB {ukb:6.0f} units {un:5.1f} link {ms:6.0f} ms')


if __name__ == '__main__':
    main()


def simulate_span(dat, frames, unit, pages_total=83 * 64, pin_frames=3, window_of=None, round_to=1):
    """ObjectDma-like model: 512-byte pages, a request takes a contiguous span; the span chosen is the one
    whose most recently used entry is oldest (MS_DMA_LRU), entries used by the last pin_frames frames are
    never displaced. round_to: allocation granule in pages. Returns {window: loads}."""
    import bisect
    starts = []          # sorted entry start pages
    ent = {}             # start page -> [key, pages, order]
    where = {}           # key -> start page
    recent = []          # key sets of the last frames
    loads = defaultdict(int); order = 0
    for tick, f in frames:
        units = {}
        for off, size in f.items():
            k, n = unit(off, bool(size & 0x8000)); units[k] = n
        order += 1
        pinned = set(units)
        for s in recent:
            pinned |= s
        for k in units:
            if k in where:
                ent[where[k]][2] = order
        for k, n in units.items():
            if k in where:
                continue
            need = -(-n // 512); need = -(-need // round_to) * round_to
            best = None; best_key = None
            cands = [0] + [s + ent[s][1] for s in starts]
            for c in cands:
                if c + need > pages_total:
                    continue
                i = bisect.bisect_right(starts, c) - 1
                if i >= 0 and starts[i] + ent[starts[i]][1] <= c:
                    i += 1
                elif i < 0:
                    i = 0
                young = 0; disp = 0; ok = True; j = i
                while j < len(starts) and starts[j] < c + need:
                    e = ent[starts[j]]
                    if e[0] in pinned:
                        ok = False; break
                    young = max(young, e[2]); disp += e[1]; j += 1
                if not ok:
                    continue
                keyv = (young, disp)
                if best_key is None or keyv < best_key:
                    best_key = keyv; best = (c, i, j)
                    if young == 0 and disp == 0:
                        break
            if best is None:
                continue          # cannot place: the frame waits (counted as a load anyway)
            c, i, j = best
            for s in starts[i:j]:
                del where[ent[s][0]]; del ent[s]
            del starts[i:j]
            bisect.insort(starts, c); ent[c] = [k, need, order]; where[k] = c
            loads[window_of(tick) if window_of else tick // 300] += 1
        recent.append(set(units))
        if len(recent) > pin_frames - 1:
            recent.pop(0)
    return loads
