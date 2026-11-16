"""Окружение кода Metal Slug в Python: память, порты, видео, ввод, звук.

Процессора здесь нет: код игры — функции Python (build/lift/mslug_code.py),
а это — то, что вокруг него на плате: ОЗУ, ПЗУ, видеопамять LSPC, палитра,
защёлки ввода-вывода, часы uPD4990A и связь со звуковым процессором.

Карта памяти MVS:
  $000000-$0FFFFF  P ROM (первые $80 байт — векторы BIOS или игры)
  $100000-$1FFFFF  64 КБ ОЗУ (зеркала)
  $200000-$2FFFFF  банк P ROM
  $300000-$3BFFFF  ввод-вывод; $3C0000 LSPC
  $400000-$7FFFFF  палитра 8 КБ
  $C00000-$CFFFFF  BIOS 128 КБ
  $D00000-$DFFFFF  ОЗУ с батарейкой 64 КБ
"""
from array import array
from pathlib import Path
import os
import time

ROOT = Path(__file__).resolve().parents[2]
ROMS = ROOT / 'build' / 'roms'
# Кэш (графика из ПЗУ, копия звуковой DLL, снимки): MS_CACHE или папка cache рядом с игрой.
CACHE_DIR = Path(os.environ.get('MS_CACHE') or ROOT / 'cache')


def _swap(b):
    out = bytearray(len(b))
    out[0::2] = b[1::2]
    out[1::2] = b[0::2]
    return bytes(out)


_raw = (ROMS / '201-p1.p1').read_bytes()
P = _swap(_raw[0x100000:]) + _swap(_raw[:0x100000])     # $000000 — второй МБ файла
BIOS = _swap((ROMS / 'sp-s2.sp1').read_bytes())
del _raw

M = bytearray(0x10000)          # рабочее ОЗУ
BACKUP = bytearray(0x10000)     # ОЗУ с батарейкой
VRAM = array('H', bytes(0x20000))
PAL = [array('H', bytes(0x2000)), array('H', bytes(0x2000))]


class Board:
    def __init__(self):
        self.bios_vectors = 1
        self.backup_locked = 1
        self.fix_bios = 1
        self.pal_bank = 0
        self.bank = 0
        # LSPC
        self.vaddr = 0
        self.vmod = 1
        self.anim_speed = 0
        self.anim_frames = 0
        self.anim_disabled = 0
        self.anim_counter = 0
        self.vline = 0
        # ввод: активная единица
        self.p1 = self.p2 = 0
        self.start1 = self.start2 = self.select1 = self.select2 = 0
        self.coin1 = self.coin2 = self.service = self.test = 0
        # часы
        self.rtc_clk = self.rtc_stb = 0
        self.rtc_cmd = 0
        self.rtc_mode = 0
        self.rtc_reg = 0
        self.rtc_half = 12000000 // 64 // 2
        self.clock = 0          # условное время в тактах 68000 (для часов)
        self.frame = 0
        self.sound = None
        self.on_frame = None
        self.watch = set()

    # ---- кадр ----
    def vblank(self):
        if not self.anim_disabled:
            if self.anim_frames == 0:
                self.anim_frames = self.anim_speed
                self.anim_counter = (self.anim_counter + 1) & 0xFF
            else:
                self.anim_frames -= 1
        self.frame += 1
        self.clock += 202752
        self.vline = 0
        if self.sound:
            self.sound.frame()
        if self.on_frame:
            self.on_frame(self)

    def game_running(self):
        """Управление у игры: BIOS ставит бит 7 в $10FD80, когда отдаёт кадры игре
        (до того — тесты платы и заставка BIOS, их не показываем)."""
        return bool(M[0xFD80] & 0x80) and not self.bios_vectors

    def watchdog(self, pc):
        if pc not in self.watch:
            self.watch.add(pc)
            print(f"[mslug] ожидание без отметки: цикл {pc:06X}")

    # ---- часы uPD4990A ----
    def rtc_now(self):
        t = time.localtime()
        bcd = lambda v: (v // 10) << 4 | v % 10
        return (bcd(t.tm_sec) | bcd(t.tm_min) << 8 | bcd(t.tm_hour) << 16 | bcd(t.tm_mday) << 24 |
                ((t.tm_wday + 1) % 7) << 32 | t.tm_mon << 36 | bcd(t.tm_year % 100) << 40)

    def rtc_write(self, v):
        din, clk, stb = v & 1, v >> 1 & 1, v >> 2 & 1
        if clk and not self.rtc_clk:
            self.rtc_cmd = (self.rtc_cmd >> 1) | din << 3
            if self.rtc_mode == 1:
                self.rtc_reg = (self.rtc_reg >> 1) | din << 47
        if stb and not self.rtc_stb:
            c = self.rtc_cmd & 0xF
            self.rtc_mode = c
            if c == 3:
                self.rtc_reg = self.rtc_now()
            elif 4 <= c <= 7:
                self.rtc_half = 12000000 // (64, 256, 2048, 4096)[c - 4] // 2
            elif 8 <= c <= 0xB:
                self.rtc_half = 12000000 * (1, 10, 30, 60)[c - 8] // 2
        self.rtc_clk, self.rtc_stb = clk, stb

    def status_a(self):
        v = 0x3F
        if self.coin1: v &= ~1
        if self.coin2: v &= ~2
        if self.service: v &= ~4
        if (self.clock // self.rtc_half) & 1: v |= 0x40
        d = (self.rtc_reg & 1) if self.rtc_mode == 1 else (self.clock // 6000000) & 1
        if d: v |= 0x80
        return v

    def status_b(self):
        v = 0x7F
        if self.start1: v &= ~1
        if self.select1: v &= ~2
        if self.start2: v &= ~4
        if self.select2: v &= ~8
        return v | 0x80

    # ---- ввод-вывод $300000-$3BFFFF ----
    def io_r8(self, a):
        k = a & 0xFE0000
        if k == 0x300000:
            if not a & 1:
                return ~self.p1 & 0xFF
            if a & 0x80:
                return 0x3F | (0 if self.test else 0x80)
            return 0xFF
        if k == 0x320000:
            if not a & 1:
                return self.sound.reply() if self.sound else 0
            return self.status_a()
        if k == 0x340000:
            return 0xFF if a & 1 else ~self.p2 & 0xFF
        if k == 0x380000:
            return 0xFF if a & 1 else self.status_b()
        return 0xFF

    def io_w8(self, a, v):
        k = a & 0xFE0000
        if k == 0x320000:
            if not a & 1 and self.sound:
                self.sound.command(v)
        elif k == 0x380000:
            if (a & 0x7F) == 0x51:
                self.rtc_write(v)
        elif k == 0x3A0000 and a & 1:
            bit = a >> 4 & 1
            sel = a >> 1 & 7
            if sel == 1:
                self.bios_vectors = 0 if bit else 1
            elif sel == 5:
                self.fix_bios = 0 if bit else 1
                if self.sound:
                    self.sound.select_bios(self.fix_bios)
            elif sel == 6:
                self.backup_locked = 0 if bit else 1
            elif sel == 7:
                self.pal_bank = 0 if bit else 1

    # ---- LSPC ----
    def lspc_r(self, a):
        r = a & 6
        if r in (0, 2):
            v = self.vaddr
            return VRAM[(0x8000 | v & 0x7FF) if v & 0x8000 else v]
        if r == 4:
            return self.vmod
        self.vline = (self.vline + 1) % 264
        v = self.vline + 0x100
        if v >= 0x200:
            v -= 264
        return (v << 7 | self.anim_counter & 7) & 0xFFFF

    def lspc_w(self, a, v):
        r = a & 0xE
        if r == 0:
            self.vaddr = v
        elif r == 2:
            s = self.vaddr
            VRAM[(0x8000 | s & 0x7FF) if s & 0x8000 else s] = v
            self.vaddr = (s & 0x8000) | ((s + self.vmod) & 0x7FFF)
        elif r == 4:
            self.vmod = v
        elif r == 6:
            self.anim_speed = v >> 8
            self.anim_disabled = 1 if v & 8 else 0


HW = Board()


# ---- медленный путь шины ----
def _r16(a):
    if a < 0x100000:
        if a < 0x80 and HW.bios_vectors:
            return BIOS[a] << 8 | BIOS[a + 1]
        return P[a] << 8 | P[a + 1]
    if a < 0x200000:
        o = a & 0xFFFF
        return M[o] << 8 | M[o + 1]
    if a < 0x300000:
        o = 0x100000 + ((HW.bank + (a - 0x200000)) % 0x100000)
        return P[o] << 8 | P[o + 1]
    if (a & 0xFE0000) == 0x3C0000:
        return HW.lspc_r(a)
    if a < 0x400000:
        return HW.io_r8(a) << 8 | HW.io_r8(a | 1)
    if a < 0x800000:
        return PAL[HW.pal_bank][(a >> 1) & 0xFFF]
    if 0xC00000 <= a < 0xD00000:
        o = a & 0x1FFFF
        return BIOS[o] << 8 | BIOS[o + 1]
    if 0xD00000 <= a < 0xE00000:
        o = a & 0xFFFF
        return BACKUP[o] << 8 | BACKUP[o + 1]
    return 0xFFFF


def _r8(a):
    if 0x300000 <= a < 0x400000 and (a & 0xFE0000) != 0x3C0000:
        return HW.io_r8(a)
    w = _r16(a & 0xFFFFFE)
    return w & 0xFF if a & 1 else w >> 8


def _w16(a, v):
    if 0x100000 <= a < 0x200000:
        o = a & 0xFFFF
        M[o] = v >> 8; M[o + 1] = v & 0xFF
    elif (a & 0xFE0000) == 0x3C0000:
        HW.lspc_w(a, v)
    elif 0x400000 <= a < 0x800000:
        PAL[HW.pal_bank][(a >> 1) & 0xFFF] = v
    elif 0x300000 <= a < 0x400000:
        HW.io_w8(a, v >> 8); HW.io_w8(a | 1, v & 0xFF)
    elif 0x200000 <= a < 0x300000:
        if a >= 0x2FFFF0:
            HW.bank = (v & 7) << 20
    elif 0xD00000 <= a < 0xE00000:
        if not HW.backup_locked:
            o = a & 0xFFFF
            BACKUP[o] = v >> 8; BACKUP[o + 1] = v & 0xFF


def _w8(a, v):
    if 0x100000 <= a < 0x200000:
        M[a & 0xFFFF] = v
    elif (a & 0xFE0000) == 0x3C0000:
        HW.lspc_w(a & ~1, v * 0x0101)
    elif 0x400000 <= a < 0x800000:
        pal = PAL[HW.pal_bank]; i = (a >> 1) & 0xFFF
        pal[i] = (pal[i] & 0xFF00 | v) if a & 1 else (pal[i] & 0xFF | v << 8)
    elif 0x300000 <= a < 0x400000:
        HW.io_w8(a, v)
    elif 0x200000 <= a < 0x300000:
        if a >= 0x2FFFF0:
            HW.bank = (v & 7) << 20
    elif 0xD00000 <= a < 0xE00000:
        if not HW.backup_locked:
            BACKUP[a & 0xFFFF] = v


# ---- быстрый путь: ОЗУ и ПЗУ ----
def rb(a):
    a &= 0xFFFFFF
    if 0x100000 <= a < 0x200000:
        return M[a & 0xFFFF]
    if 0x80 <= a < 0x100000:
        return P[a]
    return _r8(a)


def rw(a):
    a &= 0xFFFFFE
    if 0x100000 <= a < 0x200000:
        o = a & 0xFFFF
        return M[o] << 8 | M[o + 1]
    if 0x80 <= a < 0x100000:
        return P[a] << 8 | P[a + 1]
    return _r16(a)


def rl(a):
    a &= 0xFFFFFE
    if 0x100000 <= a < 0x200000 and (a & 0xFFFF) <= 0xFFFC:
        o = a & 0xFFFF
        return M[o] << 24 | M[o + 1] << 16 | M[o + 2] << 8 | M[o + 3]
    if 0x80 <= a < 0xFFFFC:
        return P[a] << 24 | P[a + 1] << 16 | P[a + 2] << 8 | P[a + 3]
    return _r16(a) << 16 | _r16((a + 2) & 0xFFFFFF)


def wb(a, v):
    a &= 0xFFFFFF
    if 0x100000 <= a < 0x200000:
        M[a & 0xFFFF] = v
    else:
        _w8(a, v)


def ww(a, v):
    a &= 0xFFFFFE
    if 0x100000 <= a < 0x200000:
        o = a & 0xFFFF
        M[o] = v >> 8; M[o + 1] = v & 0xFF
    else:
        _w16(a, v)


def wl(a, v):
    a &= 0xFFFFFE
    if 0x100000 <= a < 0x200000 and (a & 0xFFFF) <= 0xFFFC:
        o = a & 0xFFFF
        M[o] = v >> 24; M[o + 1] = v >> 16 & 255; M[o + 2] = v >> 8 & 255; M[o + 3] = v & 255
    else:
        _w16(a, v >> 16); _w16((a + 2) & 0xFFFFFF, v & 0xFFFF)
