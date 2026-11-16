"""Прогон Python-версии без окна: N кадров, снимки ОЗУ/VRAM и кадров для сверки.

    python -m mslug.headless --frames 600 [--shots 100,300] [--input script]
"""
import argparse
import hashlib
import os
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, os.environ.get('MS_CODE_DIR') or str(ROOT / 'build' / 'lift'))


class Stop(Exception):
    pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--frames', type=int, default=300)
    ap.add_argument('--hash', action='store_true', help='печатать хэш ОЗУ каждого кадра')
    ap.add_argument('--input', type=Path)
    ap.add_argument('--input-irq', action='store_true', help='кадры сценария — номера принятых прерываний кадра')
    ap.add_argument('--shots', default='')
    ap.add_argument('--dump', type=Path, help='ОЗУ на входе каждого прерывания кадра (как NG_RAM_DUMP эталона)')
    ap.add_argument('--out', type=Path, default=None, help='куда класть снимки (по умолчанию кэш/shots)')
    a = ap.parse_args()
    t0 = time.time()
    from mslug import hardware as hw
    a.out = a.out or hw.CACHE_DIR / 'shots'
    import mslug_code as code
    print(f"[mslug] код загружен за {time.time() - t0:.1f} с", flush=True)
    from mslug.inputs import Script
    script = Script(a.input) if a.input else None
    shots = {int(x) for x in a.shots.split(',') if x}
    renderer = None
    if shots:
        from mslug.video import Renderer
        renderer = Renderer()
        a.out.mkdir(parents=True, exist_ok=True)
    start = time.time()

    dump = open(a.dump, 'wb') if a.dump else None

    irqs = [0]

    def frame(board):
        f = board.frame
        if dump and code.IPL < 1:
            dump.write(hw.M); dump.write(b'\0\0\0\0')
        if script:
            script.apply(irqs[0] if a.input_irq else f, board)
        if code.IPL < 1:
            irqs[0] += 1
        if a.hash:
            # Стек ($10F000-$10F2FF) — не состояние игры: обычные подпрограммы
            # не кладут туда адрес возврата, поэтому он в хэш не входит.
            h = hashlib.md5(hw.M[:0xF000]); h.update(hw.M[0xF300:])
            print(f"{f} {h.hexdigest()[:12]} {hashlib.md5(hw.VRAM.tobytes()).hexdigest()[:12]}")
        if f in shots and board.game_running():
            img = renderer.render(board)
            renderer.save_png(img, a.out / f'py_{f:05d}.png')
        if f % 100 == 0:
            el = time.time() - start
            print(f"[mslug] кадр {f}, {f / el:.1f} кадр/с", flush=True)
        if f >= a.frames:
            raise Stop

    from mslug.sound import Sound
    hw.HW.sound = Sound()
    hw.HW.on_frame = frame
    try:
        if os.environ.get('MS_ARCADE_BIOS'):
            code.run()          # сверка с эталоном: настоящий аркадный BIOS
        else:
            from mslug import system
            system.run(code)
    except Stop:
        pass
    except getattr(code, 'Unwound', ()) as e:
        # раскрутка стека прошла через функцию с локальными регистрами:
        # эта функция должна держать регистры в общих переменных
        import traceback
        tb = e.__traceback__; name = None
        while tb:
            if tb.tb_frame.f_code.co_name.startswith('f_'):
                name = tb.tb_frame.f_code.co_name
            tb = tb.tb_next
        print(f"[mslug] раскрутка через {name} (кадр {hw.HW.frame})")
        with open(ROOT / 'build' / 'lift' / 'unwind.txt', 'a') as f:
            f.write(f"{name[2:]}\n")
        sys.exit(4)
    except code.Miss as e:
        import traceback
        traceback.print_exc(limit=-4)
        t = e.args[0] & 0xFFFFFF
        print(f"[mslug] вход без перевода: {t:06X} (кадр {hw.HW.frame})")
        with open(ROOT / 'build' / 'lift' / 'entries.txt', 'a') as f:
            f.write(f"{t:06X}\n")
        sys.exit(3)
    print(f"[mslug] {hw.HW.frame} кадров за {time.time() - start:.1f} с")


if __name__ == '__main__':
    main()
