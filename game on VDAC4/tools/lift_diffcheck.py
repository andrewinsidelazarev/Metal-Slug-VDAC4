"""Сверка переведённых функций с интерпретатором 68000 (unicorn) по вызовам.

Каждый вызов функции игры (адрес < $100000) в окне кадров исполняется
дважды из одного состояния: эталонным интерпретатором и переведённым
кодом Python. Сравниваются регистры D0-D7/A0-A7, ОЗУ, VRAM и палитра.
Вызовы, внутри которых прошёл кадр или которые вернулись не по адресу
возврата (сопрограммы), пропускаются.

  python tools/lift_diffcheck.py --input сценарий --from 1550 --to 1700 [--inside АДРЕС]

--inside: проверять только вызовы, сделанные изнутри функции АДРЕС
(первый уровень вложенности под ней) — так ошибка сужается до листа.
"""
import argparse
import copy
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'python'), str(ROOT / 'build' / 'lift'), r'E:\zx\R-Type VDAC2\Build\PythonDeps']

import unicorn as U
import unicorn.m68k_const as K
import mslug_code as code
from mslug import hardware as hw
from mslug.inputs import Script
from mslug.sound import Sound

REGS = [K.UC_M68K_REG_D0 + i for i in range(8)] + [K.UC_M68K_REG_A0 + i for i in range(8)]
NAMES = [f'd{i}' for i in range(8)] + [f'a{i}' for i in range(8)]


class Oracle:
    def __init__(self):
        uc = U.Uc(U.UC_ARCH_M68K, U.UC_MODE_BIG_ENDIAN)
        uc.ctl_set_cpu_model(K.UC_CPU_M68K_M68000)
        uc.mem_map(0x000000, 0x100000)
        uc.mem_write(0, hw.P[:0x100000])
        uc.mem_map(0x100000, 0x10000)
        uc.mem_map(0x200000, 0x100000)
        uc.mem_write(0x200000, hw.P[0x100000:0x200000])
        uc.mem_map(0xC00000, 0x20000)
        uc.mem_write(0xC00000, hw.BIOS)
        rd = lambda u, off, size, base: (hw._r8(base + off) if size == 1 else
                                         hw._r16(base + off) if size == 2 else
                                         hw._r16(base + off) << 16 | hw._r16(base + off + 2))
        def wr(u, off, size, value, base):
            a = base + off
            if size == 1: hw._w8(a, value)
            elif size == 2: hw._w16(a, value)
            else: hw._w16(a, value >> 16); hw._w16(a + 2, value & 0xFFFF)
        for base, size in ((0x300000, 0x100000), (0x400000, 0x10000), (0xD00000, 0x10000)):
            uc.mmio_map(base, size, rd, base, wr, base)
        self.uc = uc

    def run(self, entry, ret, regs, sr):
        uc = self.uc
        uc.mem_write(0x100000, bytes(hw.M))
        uc.reg_write(K.UC_M68K_REG_SR, sr)
        for r, v in zip(REGS, regs):
            uc.reg_write(r, v)
        sp = regs[15] + 4
        def stop(u, addr, size, _):
            if u.reg_read(K.UC_M68K_REG_A7) == sp:
                u.emu_stop()
        h = uc.hook_add(U.UC_HOOK_CODE, stop, begin=ret, end=ret)
        try:
            uc.emu_start(entry, 0xFFFFFFFF, count=3_000_000)
        except U.UcError as e:
            uc.hook_del(h)
            return None, str(e)
        uc.hook_del(h)
        hw.M[:] = uc.mem_read(0x100000, 0x10000)
        return [uc.reg_read(r) & 0xFFFFFFFF for r in REGS], uc.reg_read(K.UC_M68K_REG_PC)


def snapshot():
    b = hw.HW
    keep = (b.sound, b.on_frame)
    b.sound = b.on_frame = None
    st = (bytes(hw.M), bytes(hw.VRAM), [bytes(p) for p in hw.PAL], bytes(hw.BACKUP), copy.deepcopy(b.__dict__),
          [getattr(code, n) for n in NAMES + ['X', 'N', 'Z', 'V', 'C', 'S', 'IPL', 'OSP']], code._T[0])
    b.sound, b.on_frame = keep
    return st


def restore(st):
    m, v, pal, bk, d, regs, t = st
    keep = (hw.HW.sound, hw.HW.on_frame)
    hw.M[:] = m; hw.VRAM[:] = type(hw.VRAM)('H', v)
    for p, s in zip(hw.PAL, pal):
        p[:] = type(p)('H', s)
    hw.BACKUP[:] = bk
    hw.HW.__dict__.update(copy.deepcopy(d)); hw.HW.sound, hw.HW.on_frame = keep
    for n, val in zip(NAMES + ['X', 'N', 'Z', 'V', 'C', 'S', 'IPL', 'OSP'], regs):
        setattr(code, n, val)
    code._T[0] = t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--input', type=Path)
    ap.add_argument('--from', dest='start', type=int, default=0)
    ap.add_argument('--to', type=int, default=10 ** 9)
    ap.add_argument('--inside', type=lambda s: int(s, 16))
    ap.add_argument('--max', type=int, default=5)
    ap.add_argument('--input-irq', action='store_true')
    a = ap.parse_args()
    hw.HW.sound = Sound()
    script = Script(a.input) if a.input else None
    oracle = Oracle()
    state = {'depth': 0, 'inside': 0, 'checked': 0, 'bad': 0}

    class Stop(Exception):
        pass

    irqs = [0]

    def frame(b):
        if script:
            script.apply(irqs[0] if a.input_irq else b.frame, b)
        if code.IPL < 1:
            irqs[0] += 1
        if (irqs[0] if a.input_irq else b.frame) > a.to:
            raise Stop

    now = lambda: irqs[0] if a.input_irq else hw.HW.frame

    hw.HW.on_frame = frame

    def wrap(fn, entry):
        def checked(b=entry):
            f0 = now()
            active = (a.start <= f0 <= a.to and b < 0x100000 and
                      (a.inside is None or state['inside'] == 1))
            inside_mark = a.inside is not None and b == a.inside
            if inside_mark:
                state['inside'] += 1
            if not active:
                try:
                    return fn(b)
                finally:
                    if inside_mark:
                        state['inside'] -= 1
            ret = hw.rl(code.a7) & 0xFFFFFF
            st = snapshot()
            regs = [getattr(code, n) for n in NAMES]
            res, pc = oracle.run(b, ret, regs, code.getsr())
            ref = (bytes(hw.M), bytes(hw.VRAM), [bytes(p) for p in hw.PAL])
            restore(st)
            state['depth'] += 1
            try:
                r = fn(b)
            finally:
                state['depth'] -= 1
                if inside_mark:
                    state['inside'] -= 1
            if now() != f0 or r != ret or res is None or pc != ret:
                why = 'кадр' if now() != f0 else 'возврат' if r != ret else ('интерпретатор: ' + str(pc)) if res is None else f'интерпретатор остановился в {pc:06X}'
                state.setdefault('skip', {}).setdefault(why, 0)
                state['skip'][why] += 1
                return r
            state['checked'] += 1
            mine = [getattr(code, n) & 0xFFFFFFFF for n in NAMES]
            diffs = [f"{n}: интерпретатор {x:08X} перевод {y:08X}" for n, x, y in zip(NAMES, res, mine) if x != y]
            mem = [o for o in range(0x10000) if hw.M[o] != ref[0][o]]
            vr = bytes(hw.VRAM) != ref[1]
            pal = [bytes(p) for p in hw.PAL] != ref[2]
            if diffs or mem or vr or pal:
                state['bad'] += 1
                print(f"\n[!] кадр {f0}: функция {b:06X} (возврат {ret:06X}) расходится")
                print('    вход:', ' '.join(f'{n}={v:08X}' for n, v in zip(NAMES, regs)))
                print('    выход интерпретатора:', ' '.join(f'{n}={v:08X}' for n, v in zip(NAMES, res)))
                for d in diffs:
                    print('   ', d)
                for o in mem[:12]:
                    print(f"    ОЗУ {0x100000 + o:06X}: интерпретатор {ref[0][o]:02X} перевод {hw.M[o]:02X}")
                if len(mem) > 12:
                    print(f"    ... всего {len(mem)} байт ОЗУ")
                if vr: print('    VRAM отличается')
                if pal: print('    палитра отличается')
                if state['bad'] >= a.max:
                    raise Stop
            return r
        return checked

    for name in [n for n in dir(code) if n.startswith('f_')]:
        fn = getattr(code, name)
        setattr(code, name, wrap(fn, int(name[2:], 16)))
    for k, (fn, lab) in list(code.ENTRY.items()):
        code.ENTRY[k] = (wrap(fn, lab), lab)
    try:
        code.run()
    except Stop:
        pass
    print('пропущено:', state.get('skip'))
    print(f"\nпроверено вызовов: {state['checked']}, расхождений: {state['bad']}")


if __name__ == '__main__':
    main()
