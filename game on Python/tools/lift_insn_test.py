"""Проверка правил перевода 68000 → Python по всем формам инструкций сразу.

Из кода игры и BIOS берутся все формы инструкций (операция, размер, режимы
адресации, условие); для каждой — несколько настоящих экземпляров. Каждый
экземпляр исполняется из случайного состояния дважды: переводом (как его
выдаёт генератор, со всеми флагами) и интерпретатором 68000 (unicorn).
Сравниваются регистры, флаги и ОЗУ. Отдельно проверяются слитые условия
«сравнение + переход» (флаги не заводятся, условие считается напрямую).

    python tools/lift_insn_test.py --ir recomp_ir.txt [--trials 200]
"""
import argparse
import random
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'python'), str(ROOT / 'build' / 'lift'),
                r'E:\zx\R-Type VDAC2\Build\PythonDeps']

import unicorn as U
import unicorn.m68k_const as K
from lift68k import load
import lift68k_py as L
import mslug_code as code
from mslug import hardware as hw

REGS = [K.UC_M68K_REG_D0 + i for i in range(8)] + [K.UC_M68K_REG_A0 + i for i in range(8)]
NAMES = [f'd{i}' for i in range(8)] + [f'a{i}' for i in range(8)]
SKIP = {'ori_sr', 'andi_sr', 'eori_sr', 'move_to_sr', 'bra', 'bcc', 'dbcc', 'jmp', 'jsr', 'bsr', 'rts', 'rte', 'rtr', 'trap', 'trapv', 'stop', 'illegal',
        'linea', 'linef', 'reset', 'move_to_usp', 'move_from_usp', 'chk', 'nop'}
CC = [lambda f: True, lambda f: False,
      lambda f: not f['C'] and not f['Z'], lambda f: f['C'] or f['Z'],
      lambda f: not f['C'], lambda f: f['C'], lambda f: not f['Z'], lambda f: f['Z'],
      lambda f: not f['V'], lambda f: f['V'], lambda f: not f['N'], lambda f: f['N'],
      lambda f: f['N'] == f['V'], lambda f: f['N'] != f['V'],
      lambda f: not f['Z'] and f['N'] == f['V'], lambda f: f['Z'] or f['N'] != f['V']]


class Stub:
    def __init__(self, ins):
        self.ins = ins
        self.live_out = defaultdict(lambda: L.ALL)
        self.flag_du = {a: L.flags_du(i) for a, i in ins.items()}


def form(i):
    e = lambda x: (x.mode, x.xlong if x.mode in ('idx', 'pcidx') else 0)
    return (i.op, i.size, e(i.src), e(i.dst), i.shift_reg, i.cond if i.op == 'scc' else 0,
            i.dst.reg == 7 or i.src.reg == 7)


def uc_new():
    uc = U.Uc(U.UC_ARCH_M68K, U.UC_MODE_BIG_ENDIAN)
    uc.ctl_set_cpu_model(K.UC_CPU_M68K_M68000)
    RX = U.UC_PROT_READ | U.UC_PROT_EXEC
    uc.mem_map(0x000000, 0x100000); uc.mem_write(0, hw.P[:0x100000]); uc.mem_protect(0, 0x100000, RX)
    uc.mem_map(0x100000, 0x10000)
    uc.mem_map(0x200000, 0x100000); uc.mem_write(0x200000, hw.P[0x100000:0x200000]); uc.mem_protect(0x200000, 0x100000, RX)
    uc.mem_map(0xC00000, 0x20000); uc.mem_write(0xC00000, hw.BIOS); uc.mem_protect(0xC00000, 0x20000, RX)
    return uc


def compile_body(lines, name):
    src = f"def {name}():\n    global d0, d1, d2, d3, d4, d5, d6, d7, a0, a1, a2, a3, a4, a5, a6, a7, X, N, Z, V, C\n"
    src += ''.join('    ' + l + '\n' for l in lines) or '    pass\n'
    ns = code.__dict__
    exec(compile(src, name, 'exec'), ns)
    return ns[name]


def rand_state(rng):
    regs = []
    for k in range(16):
        if k < 8:
            regs.append(rng.choice([rng.getrandbits(32), rng.randrange(0, 0x200), rng.randrange(0, 0x10000),
                                    rng.choice([0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x80000000, 0xFFFFFFFF])]))
        else:
            regs.append(0x100000 + (rng.randrange(0x2000, 0xE000) & ~1))
    sr = 0x2700 | rng.getrandbits(5)
    ram = bytes(rng.getrandbits(8) for _ in range(0x10000)) if rng.random() < 0.02 else None
    return regs, sr, ram


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ir', type=Path, default=Path(r'E:\zx\cache\tmp\lift\gen\recomp_ir.txt'))
    ap.add_argument('--trials', type=int, default=60)
    ap.add_argument('--per-form', type=int, default=4)
    a = ap.parse_args()
    ins = load(a.ir)
    prog = Stub(ins)
    em = L.Emitter(prog); em.prom = hw.P[:0x100000]; em.bios = hw.BIOS
    forms = defaultdict(list)
    fused = defaultdict(list)
    for i in sorted(ins.values(), key=lambda x: x.addr):
        if i.op in SKIP:
            continue
        k = form(i)
        if len(forms[k]) < a.per_form:
            forms[k].append(i)
        n = ins.get(i.next)
        if n is not None and n.op == 'bcc' and i.op in L.Emitter.FUSABLE and not (i.op == 'move' and i.dst.mode == 'an'):
            fk = k + (n.cond,)
            if len(fused[fk]) < 2:
                fused[fk].append((i, n))
    print(f"форм инструкций: {len(forms)}, слитых условий: {len(fused)}")
    hw.HW.bios_vectors = 0

    class Odd(Exception):
        pass

    def guard(f, name):
        def g(a, *v):
            if a & 1:
                raise Odd
            return f(a, *v)
        return g
    for n in ('rw', 'rl', 'ww', 'wl'):
        setattr(code, n, guard(getattr(code, n), n))
    uc = uc_new()
    rng = random.Random(1)
    base_ram = bytes(rng.getrandbits(8) for _ in range(0x10000))
    bad = defaultdict(list)
    tested = 0

    def run_both(i, fn, trial_rng, cond=None):
        regs, sr, ram = rand_state(trial_rng)
        ram = ram or base_ram
        # интерпретатор
        uc.mem_write(0x100000, ram)
        uc.reg_write(K.UC_M68K_REG_SR, sr)
        for r, v in zip(REGS, regs):
            uc.reg_write(r, v)
        # После инструкции — MOVE.W SR,$10FFF0 (флаги из самой программы: unicorn
        # не отдаёт свежий SR через регистр), затем вернуть байты ПЗУ.
        patch = bytes([0x40, 0xF9, 0x00, 0x10, 0xFF, 0xF0])
        saved = bytes(uc.mem_read(i.next, 6))
        pg = i.next & ~0xFFF
        uc.mem_protect(pg, 0x2000, U.UC_PROT_ALL)
        uc.mem_write(i.next, patch)
        uc.mem_protect(pg, 0x2000, U.UC_PROT_READ | U.UC_PROT_EXEC)
        try:
            uc.emu_start(i.addr, i.next + 6, count=2)
        except U.UcError:
            uc.mem_protect(pg, 0x2000, U.UC_PROT_ALL); uc.mem_write(i.next, saved)
            uc.mem_protect(pg, 0x2000, U.UC_PROT_READ | U.UC_PROT_EXEC)
            return None
        uc.mem_protect(pg, 0x2000, U.UC_PROT_ALL); uc.mem_write(i.next, saved)
        uc.mem_protect(pg, 0x2000, U.UC_PROT_READ | U.UC_PROT_EXEC)
        if uc.reg_read(K.UC_M68K_REG_PC) != i.next + 6:
            return None
        u_regs = [uc.reg_read(r) & 0xFFFFFFFF for r in REGS]
        u_sr = int.from_bytes(uc.mem_read(0x10FFF0, 2), 'big')
        u_ram = bytearray(uc.mem_read(0x100000, 0x10000))
        u_ram[0xFFF0:0xFFF2] = ram[0xFFF0:0xFFF2]
        u_ram = bytes(u_ram)
        # перевод
        hw.M[:] = ram
        for n, v in zip(NAMES, regs):
            setattr(code, n, v)
        code.S = 1; code.IPL = 7; code.OSP = 0
        code.set_ccr(sr)
        try:
            res = fn()
        except Odd:
            return None
        except Exception as e:
            return ('исключение', repr(e))
        p_regs = [getattr(code, n) & 0xFFFFFFFF for n in NAMES]
        uf = {'X': u_sr >> 4 & 1, 'N': u_sr >> 3 & 1, 'Z': u_sr >> 2 & 1, 'V': u_sr >> 1 & 1, 'C': u_sr & 1}
        out = []
        for n, x, y in zip(NAMES, u_regs, p_regs):
            if x != y:
                out.append(f"{n} {x:08X}≠{y:08X}")
        if cond is None:
            use, d = L.flags_du(i)
            for f, bit in (('X', 16), ('N', 8), ('Z', 4), ('V', 2), ('C', 1)):
                if (d | use) & bit and int(bool(getattr(code, f))) != uf[f]:
                    out.append(f"{f} {uf[f]}≠{int(bool(getattr(code, f)))}")
        else:
            want = bool(CC[cond](uf))
            if bool(res) != want:
                out.append(f"условие {cond}: надо {want}, вышло {bool(res)}")
        if bytes(hw.M) != u_ram:
            o = next(k for k in range(0x10000) if hw.M[k] != u_ram[k])
            out.append(f"ОЗУ {0x100000 + o:06X} {u_ram[o]:02X}≠{hw.M[o]:02X}")
        return ('расхождение', out, regs, sr) if out else 'ok'

    for k, items in forms.items():
        for i in items:
            lines = []
            try:
                em.insn(i, lines, False)
            except Exception as e:
                bad[k].append((i, ['генератор: ' + repr(e)])); continue
            fn = compile_body(lines, f"t_{i.addr:06X}")
            for t in range(a.trials):
                r = run_both(i, fn, random.Random(i.addr * 1000 + t))
                if r is None or r == 'ok':
                    continue
                tested += 1
                bad[k].append((i, r[1] if r[0] == 'расхождение' else [r[1]], lines))
                break
    for fk, pairs in fused.items():
        for i, n in pairs:
            lines = []
            em.fused_size = None
            try:
                em.insn(i, lines, True)
            except Exception:
                continue
            sz = i.size
            if i.op in ('cmpa', 'moveq', 'swap', 'btst', 'bchg', 'bclr', 'bset'):
                sz = 4
            if em.fused_size:
                sz = em.fused_size
            c = L.Emitter.fused_cond(i, n.cond, sz)
            if c is None:
                continue
            fn = compile_body(lines + [f"return {c}"], f"u_{i.addr:06X}")
            for t in range(a.trials):
                r = run_both(i, fn, random.Random(i.addr * 7000 + t), cond=n.cond)
                if r is None or r == 'ok':
                    continue
                bad[('слитое',) + fk].append((i, r[1] if r[0] == 'расхождение' else [r[1]], lines + [f"return {c}"]))
                break
    noise = lambda k: any(x in str(k) for x in ("'idx'", "'pcidx'", "abcd", "sbcd", "nbcd", "divs", "divu"))
    print(f"неверных правил: {len(bad)}, из них без индексной адресации, BCD и деления: {sum(not noise(k) for k in bad)}")
    for k, lst in bad.items():
        if noise(k):
            continue
        i, msg = lst[0][0], lst[0][1]
        print(f"\n{k}\n   пример {i.addr:06X}: {'; '.join(msg[:4])}")
        if len(lst[0]) > 2:
            for l in lst[0][2][:8]:
                print('      ', l)


if __name__ == '__main__':
    main()
