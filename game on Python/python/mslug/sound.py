"""Звук Python-версии: звуковой драйвер M1 и YM2610 из mslug_audio_capture.dll.

На ПК это просто источник звука и ответов драйвера для кода игры: команда
в $320000 уходит драйверу, ответ читается оттуда же. Время звука идёт
кадрами (55 555 отсчётов в секунду, 938,6 на кадр 59,185 Гц); опрос ответа
в цикле немного продвигает его, как это было бы на плате.

Музыка и звуковые эффекты играют два отдельных экземпляра драйвера: так у них
своя громкость (экран OPTION). Команды драйвера (см. tools/build_audio_bank.py):
$20-$2C и $02 — музыка; $10/$11 + номер и $0F — эффекты; остальное — обоим.
"""
import ctypes
import json
import shutil
import numpy as np
from .hardware import ROOT, ROMS, CACHE_DIR

RATE = 55555
PER_FRAME = RATE / 59.185
SETTINGS = ROOT / 'build' / 'settings.json'
LEVELS = 10                     # громкость 0..10
MUSIC, SFX = 0, 1
SFX_PREFIX = (0x10, 0x11)
SFX_DIRECT = (0x0F,)
MUSIC_DIRECT = (0x02,) + tuple(range(0x20, 0x2D))


def load_volume():
    try:
        v = json.loads(SETTINGS.read_text())
        return [max(0, min(LEVELS, int(v.get('music', 8)))), max(0, min(LEVELS, int(v.get('sfx', 8))))]
    except Exception:
        return [8, 8]


def save_volume(vol):
    try:
        SETTINGS.write_text(json.dumps({'music': vol[MUSIC], 'sfx': vol[SFX]}))
    except Exception:
        pass


class Driver:
    """Один экземпляр звукового драйвера (Z80 + YM2610) из DLL."""

    def __init__(self, path, roms):
        dll = ctypes.CDLL(str(path))
        self.dll = dll
        self._keep = [ctypes.create_string_buffer(b, len(b)) for b in roms]
        dll.ms_capture_init(*self._keep)
        dll.ms_capture_reset(1)
        dll.ms_capture_render.restype = ctypes.c_uint
        dll.ms_capture_reply.restype = ctypes.c_uint
        self.buf = np.zeros(8192 * 2, np.int16)

    def render(self, n):
        got = self.dll.ms_capture_render(self.buf.ctypes.data_as(ctypes.c_void_p), n)
        return self.buf[:got * 2]


class Sound:
    def __init__(self, sink=None):
        dll = ROOT / 'build/native/Release/mslug_audio_capture.dll'
        # Второй экземпляр — копия DLL под другим именем (своё состояние в памяти).
        copy = CACHE_DIR / 'mslug_audio_sfx.dll'
        try:
            copy.parent.mkdir(parents=True, exist_ok=True)
            if not copy.exists() or copy.stat().st_size != dll.stat().st_size:
                shutil.copyfile(dll, copy)
        except OSError:
            copy = None
        m1 = (ROMS / '201-m1.m1').read_bytes()
        sm1 = (ROMS / 'sm1.sm1').read_bytes()
        vrom = (ROMS / '201-v1.v1').read_bytes() + (ROMS / '201-v2.v2').read_bytes()
        roms = (m1, sm1, vrom)
        self.drivers = [Driver(dll, roms)]
        if copy is not None:
            self.drivers.append(Driver(copy, roms))
        self.volume = load_volume()
        self.due = 0.0
        self.done = 0
        self.sink = sink
        self.bios = 1
        self.prefix = False             # прошлая команда — префикс эффекта
        self.last = 0                   # чей ответ читает игра

    def set_volume(self, which, level):
        self.volume[which] = max(0, min(LEVELS, level))
        save_volume(self.volume)

    def _render(self, n):
        n = max(0, min(n, 8192))
        if not n:
            return
        parts = [d.render(n) for d in self.drivers]
        self.done += n
        if not self.sink:
            return
        if len(parts) == 1:
            out = parts[0].astype(np.int32) * self.volume[MUSIC] // LEVELS
        else:
            k = min(len(parts[0]), len(parts[1]))
            out = (parts[0][:k].astype(np.int32) * self.volume[MUSIC]
                   + parts[1][:k].astype(np.int32) * self.volume[SFX]) // LEVELS
        if len(out):
            self.sink(np.clip(out, -32768, 32767).astype(np.int16))

    def command(self, v):
        v &= 0xFF
        if len(self.drivers) == 1:
            self.drivers[0].dll.ms_capture_command(v)
            return
        if self.prefix or v in SFX_PREFIX or v in SFX_DIRECT:
            target = (SFX,)
        elif v in MUSIC_DIRECT:
            target = (MUSIC,)
        else:
            target = (MUSIC, SFX)       # сброс, остановка и прочие общие команды
        self.prefix = v in SFX_PREFIX and not self.prefix
        for t in target:
            self.drivers[t].dll.ms_capture_command(v)
        self.last = target[0]

    def reply(self):
        # Опрос ответа: драйвер успевает чуть продвинуться, но не дальше кадра вперёд.
        if self.done < self.due + PER_FRAME:
            self._render(4)
        return self.drivers[self.last].dll.ms_capture_reply() & 0xFF

    def select_bios(self, bios):
        if bios != self.bios:
            self.bios = bios
            for d in self.drivers:
                d.dll.ms_capture_reset(bios)

    def frame(self):
        self.due += PER_FRAME
        self._render(int(self.due) - self.done)
