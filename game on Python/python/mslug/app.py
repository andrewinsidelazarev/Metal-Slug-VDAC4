"""Metal Slug на Python: окно 320×224 без масштабирования, клавиатура, звук.

    run_python.cmd   (или python -m mslug.app)

Клавиши: стрелки — движение; Z — огонь (A), X — прыжок (B), C — граната (C),
V — D; 5 — монета, 1 — старт; F2 — тест; Esc — выход.
Код игры — build/lift/mslug_code.py (переведён из 68000 tools/lift68k_py.py).
"""
import os
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'build' / 'lift'))

import numpy as np
import pygame

from . import hardware as hw
from .video import Renderer, W, H
from .sound import Sound, RATE

# Стрелки — движение; Z, Пробел, Enter — огонь и старт; X — прыжок; C — граната;
# Esc — главное меню.
KEYS = {pygame.K_UP: ('p1', 1), pygame.K_DOWN: ('p1', 2), pygame.K_LEFT: ('p1', 4), pygame.K_RIGHT: ('p1', 8),
        pygame.K_z: ('p1', 16), pygame.K_SPACE: ('p1', 16), pygame.K_RETURN: ('p1', 16), pygame.K_KP_ENTER: ('p1', 16),
        pygame.K_x: ('p1', 32), pygame.K_c: ('p1', 64)}
FRAME = 1 / 59.185
# Видимая область игр Neo Geo — 304 точки: по 8 крайних слева и справа всегда пустые.
LEFT, VIS_W = 8, 304
SCALE = int(os.environ.get('MS_SCALE', '3'))           # окно 3x: 912×672, точки без сглаживания
QUIT_AFTER = int(os.environ.get('MS_APP_FRAMES', '0'))   # для проверки: выйти после N кадров


class Quit(Exception):
    pass


class Stream:
    """Звук через общий микшер pygame — устройство вывода Windows по умолчанию.
    Без стыков: новый кусок ставится в очередь канала, только когда она пуста,
    и забирает всё накопленное (запас — не больше 120 мс)."""
    LIMIT = int(RATE * 0.12) * 2

    def __init__(self):
        pygame.mixer.init(RATE, -16, 2, 1024)
        self.channel = pygame.mixer.Channel(0)
        self.acc = np.zeros(0, np.int16)

    def push(self, data):
        self.acc = np.concatenate((self.acc, data))[-self.LIMIT * 2:]
        if self.channel.get_queue() is not None or len(self.acc) < int(RATE * 0.03) * 2:
            return
        snd = pygame.mixer.Sound(buffer=self.acc.tobytes())
        self.acc = np.zeros(0, np.int16)
        if self.channel.get_busy():
            self.channel.queue(snd)
        else:
            self.channel.play(snd)


def main():
    pygame.init()
    screen = pygame.display.set_mode((VIS_W * SCALE, H * SCALE))
    pygame.display.set_caption('Metal Slug — Python')
    import mslug_code as code
    renderer = Renderer()
    try:
        stream = Stream()
    except Exception as e:
        print(f"[mslug] без звука: {e}")
        stream = None
    pending = []

    def sink(samples):
        pending.append(samples)

    board = hw.HW
    board.sound = Sound(sink)
    clock = {'next': time.perf_counter()}
    surf = pygame.Surface((VIS_W, H), depth=32)

    def frame(b):
        # Загрузка BIOS (тесты памяти, часов, звука) идёт невидимо и без пауз:
        # окно показывает только то, что рисует сама игра.
        if not b.game_running():
            pygame.event.pump()
            pending.clear()
            clock['next'] = time.perf_counter()
            return
        if QUIT_AFTER and b.frame >= QUIT_AFTER:
            raise Quit
        for ev in pygame.event.get():
            if ev.type == pygame.QUIT:
                raise Quit
            if ev.type == pygame.KEYDOWN and ev.key == pygame.K_ESCAPE:
                # Esc — всегда в главное меню START/OPTION (закрыть окно — крестиком)
                from . import system
                pending.clear()
                raise system.ToMenu
        keys = pygame.key.get_pressed()
        for f in ('p1', 'start1', 'coin1', 'test'):
            setattr(b, f, 0)
        for k, (f, bit) in KEYS.items():
            if keys[k]:
                setattr(b, f, getattr(b, f) | bit)
        fb = renderer.render(b)
        pygame.surfarray.blit_array(surf, fb[:, LEFT:LEFT + VIS_W].T)
        if SCALE == 1:
            screen.blit(surf, (0, 0))
        else:
            pygame.transform.scale(surf, screen.get_size(), screen)
        pygame.display.flip()
        if stream is not None and pending:
            stream.push(np.concatenate(pending))
        pending.clear()
        clock['next'] += FRAME
        wait = clock['next'] - time.perf_counter()
        if wait > 0:
            time.sleep(wait)
        elif wait < -0.25:
            clock['next'] = time.perf_counter()

    board.on_frame = frame
    try:
        if os.environ.get('MS_ARCADE_BIOS'):
            code.run()          # сверка с эталоном: настоящий аркадный BIOS
        else:
            from mslug import system
            system.run(code)
    except Quit:
        pass
    pygame.quit()


if __name__ == '__main__':
    main()
