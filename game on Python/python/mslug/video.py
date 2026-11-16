"""Видео Neo Geo для Python-версии: спрайты LSPC и fix-слой, 320×224 без масштаба.

Порядок и правила те же, что у видеочипа (и у эталона neogeorecomp/src/video.c):
381 спрайт, не больше 96 на строку, липкий бит продолжает предыдущий
спрайт, вертикальное сжатие через ПЗУ L0, горизонтальное — выбросом точек.
Тайлы C ROM разворачиваются в байт на точку один раз при загрузке.
"""
from pathlib import Path
import numpy as np
from numba import njit

from .hardware import ROMS, VRAM, PAL, HW, CACHE_DIR

W, H = 320, 224
FIRST = 16

ZOOM_X = np.array([
    [0,0,0,0,0,0,0,0,1,0,0,0,0,0,0,0], [0,0,0,0,1,0,0,0,1,0,0,0,0,0,0,0],
    [0,0,0,0,1,0,0,0,1,0,0,0,1,0,0,0], [0,0,1,0,1,0,0,0,1,0,0,0,1,0,0,0],
    [0,0,1,0,1,0,0,0,1,0,0,0,1,0,1,0], [0,0,1,0,1,0,1,0,1,0,0,0,1,0,1,0],
    [0,0,1,0,1,0,1,0,1,0,1,0,1,0,1,0], [1,0,1,0,1,0,1,0,1,0,1,0,1,0,1,0],
    [1,0,1,0,1,0,1,0,1,1,1,0,1,0,1,0], [1,0,1,1,1,0,1,0,1,1,1,0,1,0,1,0],
    [1,0,1,1,1,0,1,0,1,1,1,0,1,0,1,1], [1,0,1,1,1,0,1,1,1,1,1,0,1,0,1,1],
    [1,0,1,1,1,0,1,1,1,1,1,0,1,1,1,1], [1,1,1,1,1,0,1,1,1,1,1,0,1,1,1,1],
    [1,1,1,1,1,0,1,1,1,1,1,1,1,1,1,1], [1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1]], dtype=np.uint8)

CACHE = CACHE_DIR / 'gfx'          # декодированная графика (из ПЗУ, при первом запуске)


def _bits(b):
    return np.unpackbits(b[..., None], axis=-1, bitorder='little')


def decode_sprites():
    path = CACHE / 'spr.npy'
    if path.exists():
        return np.load(path, mmap_mode='r')
    parts = []
    for a, b in (('201-c1.c1', '201-c2.c2'), ('201-c3.c3', '201-c4.c4')):
        x = np.frombuffer((ROMS / a).read_bytes(), np.uint8)
        y = np.frombuffer((ROMS / b).read_bytes(), np.uint8)
        z = np.empty(x.size * 2, np.uint8); z[0::2] = x; z[1::2] = y
        parts.append(z)
    crom = np.concatenate(parts).reshape(-1, 128)
    t = crom.shape[0]
    out = np.empty((t, 16, 16), np.uint8)
    for half, off in ((0, 0x40), (8, 0)):
        rows = crom[:, off:off + 64].reshape(t, 16, 4)
        bits = [_bits(rows[:, :, k]) for k in range(4)]   # t,16,8
        out[:, :, half:half + 8] = (bits[3] << 3) | (bits[1] << 2) | (bits[2] << 1) | bits[0]
    CACHE.mkdir(parents=True, exist_ok=True)
    np.save(path, out.reshape(t, 256))
    return out.reshape(t, 256)


def decode_fix(rom):
    r = np.frombuffer(rom, np.uint8).reshape(-1, 32)
    t = r.shape[0]
    out = np.empty((t, 8, 8), np.uint8)
    for p, off in enumerate((0x10, 0x18, 0x00, 0x08)):
        b = r[:, off:off + 8]
        out[:, :, p * 2] = b & 15
        out[:, :, p * 2 + 1] = b >> 4
    return out.reshape(t, 64)


def pens_of(words):
    w = np.asarray(words, np.uint32)
    dark = (w >> 15) & 1
    r = ((w >> 7) & 0x1E) | ((w >> 14) & 1)
    g = ((w >> 3) & 0x1E) | ((w >> 13) & 1)
    b = ((w << 1) & 0x1E) | ((w >> 12) & 1)
    nd = 1 - dark
    r = ((r << 1) | nd) * 255 // 63
    g = ((g << 1) | nd) * 255 // 63
    b = ((b << 1) | nd) * 255 // 63
    return (0xFF000000 | (r << 16) | (g << 8) | b).astype(np.uint32)


@njit(cache=True)
def _render(vram, pens, spr, mask, fix, fix_tiles, zoom_rom, zoom_x, anim, fb):
    for line in range(H):
        scanline = line + FIRST
        row = fb[line]
        bd = pens[0xFFF]
        for i in range(W):
            row[i] = bd
        x = 0; y = 0; rows = 0; zy = 0; zx = 0; drawn = 0
        for n in range(381):
            ctl = vram[0x8200 + n]
            zoom = vram[0x8000 + n]
            if ctl & 0x40:
                x = (x + zx + 1) & 0x1FF
                zx = (zoom >> 8) & 0x0F
            else:
                y = 0x200 - (ctl >> 7)
                x = vram[0x8400 + n] >> 7
                zy = zoom & 0xFF
                zx = (zoom >> 8) & 0x0F
                rows = ctl & 0x3F
            if rows == 0:
                continue
            r2 = rows if rows <= 0x20 else 0x20
            max_y = (y + r2 * 16 - 1) & 0x1FF
            if max_y >= y:
                if not (scanline >= y and scanline <= max_y):
                    continue
            elif not (scanline >= y or scanline <= max_y):
                continue
            drawn += 1
            if drawn > 96:
                break
            if x >= 0x140 and x <= 0x1F0:
                continue
            sl = (scanline - y) & 0x1FF
            zl = sl & 0xFF
            inv = sl & 0x100
            if inv:
                zl ^= 0xFF
            if rows > 0x20:
                zl %= (zy + 1) << 1
                if zl > zy:
                    zl = ((zy + 1) << 1) - 1 - zl
                    inv = 0 if inv else 1
            yt = zoom_rom[(zy << 8) | zl]
            tile = yt >> 4; trow = yt & 0x0F
            if inv:
                trow ^= 0x0F; tile ^= 0x1F
            tm = (n << 6) | (tile << 1)
            attr = vram[tm + 1]
            code = vram[tm] | ((attr << 12) & 0xF0000)
            if attr & 8:
                code = (code & ~7) | (anim & 7)
            elif attr & 4:
                code = (code & ~3) | (anim & 3)
            if attr & 2:
                trow ^= 0x0F
            base = (code & mask)
            pal = (attr >> 8) << 4
            px = x
            for i in range(16):
                if not zoom_x[zx, i]:
                    continue
                c = np.int64(spr[base, trow * 16 + (15 - i if attr & 1 else i)])
                if c and px < W:
                    row[px] = pens[pal + c]
                px = (px + 1) & 0x1FF
        mrow = scanline >> 3; fy = scanline & 7
        for col in range(40):
            e = vram[0x7000 + (col << 5) + mrow]
            code = e & 0x0FFF
            if code >= fix_tiles:
                continue
            pal = (e >> 12) << 4
            for i in range(8):
                c = np.int64(fix[code, fy * 8 + i])
                if c:
                    row[col * 8 + i] = pens[pal + c]


class Renderer:
    def __init__(self):
        self.spr = decode_sprites()
        t = self.spr.shape[0]; p = 1
        while p < t:
            p <<= 1
        self.mask = p - 1
        self.fix_cart = decode_fix((ROMS / '201-s1.s1').read_bytes())
        self.fix_bios = decode_fix((ROMS / 'sfix.sfix').read_bytes())
        self.zoom = np.frombuffer((ROMS / '000-lo.lo').read_bytes()[:0x10000], np.uint8).astype(np.int64)
        self.fb = np.zeros((H, W), np.uint32)

    def render(self, board=HW):
        vram = np.frombuffer(VRAM, np.uint16).astype(np.int64)
        pens = pens_of(np.frombuffer(PAL[board.pal_bank], np.uint16))
        fix = self.fix_bios if board.fix_bios else self.fix_cart
        _render(vram, pens, self.spr, self.mask, fix, fix.shape[0], self.zoom, ZOOM_X,
                board.anim_counter, self.fb)
        return self.fb

    @staticmethod
    def save_png(fb, path):
        import pygame
        rgb = np.dstack([(fb >> 16) & 255, (fb >> 8) & 255, fb & 255]).astype(np.uint8)
        surf = pygame.surfarray.make_surface(rgb.swapaxes(0, 1))
        pygame.image.save(surf, str(path))
