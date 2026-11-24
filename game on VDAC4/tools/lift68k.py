"""Разбор кода 68000 Metal Slug в алгоритм: функции, блоки, переходы, вызовы.

Вход — промежуточное представление, которое пишет переводчик m68krecomp
(build/native/generated/recomp_ir.txt): каждая найденная инструкция со всеми
полями разбора. Здесь из машинного кода вынимается алгоритм, а машина под ним
не повторяется: функция — это код от цели JSR/BSR (или входа прерывания) до
RTS; регистры станут переменными, флаги — только там, где их читают.

Этот этап: функции, базовые блоки, граф вызовов, косвенные переходы.
"""
import argparse
import json
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from prepare_roms import ROOT

EA = ['none', 'dn', 'an', 'ind', 'postinc', 'predec', 'd16', 'idx', 'abs', 'pcd16', 'pcidx', 'imm']


@dataclass
class Ea:
    mode: str
    reg: int
    disp: int
    xreg: int
    xlong: int
    value: int


@dataclass
class Insn:
    addr: int
    length: int
    opcode: int
    op: str
    size: int
    src: Ea
    dst: Ea
    cond: int
    target: int
    reglist: int
    shift_reg: int
    data: int
    cycles: int
    entry: bool

    @property
    def next(self):
        return self.addr + self.length


def load(path):
    insns = {}
    for line in open(path):
        p = line.split()
        if p[0] != 'I':
            continue
        v = [int(x) for x in p[1:4]] + [p[4]] + [int(x) for x in p[5:]]
        addr, length, opcode, op, size = v[:5]
        src = Ea(EA[v[5]], *v[6:11])
        dst = Ea(EA[v[11]], *v[12:17])
        cond, target, reglist, shift_reg, data, cycles, entry = v[17:24]
        insns[addr] = Insn(addr, length, opcode, op, size, src, dst, cond, target, reglist, shift_reg, data, cycles, bool(entry))
    return insns


# Операции, после которых управление не идёт на следующую инструкцию.
NO_FALL = {'bra', 'jmp', 'rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'}


def static_target(ea):
    return ea.value & 0xFFFFFF if ea.mode in ('abs', 'pcd16') else None


@dataclass
class Function:
    entry: int
    blocks: dict = field(default_factory=dict)     # начало блока -> список адресов
    calls: set = field(default_factory=set)        # статические цели вызовов
    indirect_calls: int = 0
    indirect_jumps: int = 0
    tail_jumps: set = field(default_factory=set)   # JMP/BRA на чужой код
    returns: int = 0


def find_functions(insns):
    entries = set()
    for i in insns.values():
        if i.op in ('bsr',):
            entries.add(i.target & 0xFFFFFF)
        elif i.op == 'jsr':
            t = static_target(i.src)
            if t is not None:
                entries.add(t)
    return entries


def explore(insns, entry, entries):
    """Тело функции: всё достижимое от entry по ветвлениям и проходу, не
    заходя в чужие входы (переход на них — хвостовой вызов)."""
    f = Function(entry)
    seen = set(); work = [entry]; leaders = {entry}
    while work:
        a = work.pop()
        if a in seen or a not in insns:
            continue
        seen.add(a)
        i = insns[a]
        if i.op in ('bra', 'bcc', 'dbcc'):
            t = i.target & 0xFFFFFF
            if t in entries and t != entry:
                f.tail_jumps.add(t)
            else:
                leaders.add(t); work.append(t)
            if i.op != 'bra':
                leaders.add(i.next); work.append(i.next)
            continue
        if i.op in ('bsr', 'jsr'):
            if i.op == 'bsr':
                f.calls.add(i.target & 0xFFFFFF)
            else:
                t = static_target(i.src)
                if t is None:
                    f.indirect_calls += 1
                else:
                    f.calls.add(t)
            work.append(i.next)
            continue
        if i.op == 'jmp':
            t = static_target(i.src)
            if t is None:
                f.indirect_jumps += 1
            elif t in entries and t != entry:
                f.tail_jumps.add(t)
            else:
                leaders.add(t); work.append(t)
            continue
        if i.op in ('rts', 'rte', 'rtr'):
            f.returns += 1
            continue
        if i.op in NO_FALL:
            continue
        work.append(i.next)
    # базовые блоки
    for leader in sorted(leaders & seen):
        block = []; a = leader
        while a in seen:
            block.append(a)
            i = insns[a]
            if i.op in NO_FALL or i.op in ('bcc', 'dbcc', 'bsr', 'jsr') or i.next in leaders:
                break
            a = i.next
        f.blocks[leader] = block
    return f


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--ir', type=Path, default=ROOT / 'build/native/generated/recomp_ir.txt')
    ap.add_argument('--report', type=Path, default=ROOT / 'build/lift/report.json')
    a = ap.parse_args()
    insns = load(a.ir)
    entries = find_functions(insns)
    # входы диспетчера, которые не являются целями вызовов (векторы, таблицы, точки возобновления)
    dispatch = {i.addr for i in insns.values() if i.entry}
    funcs = {e: explore(insns, e, entries) for e in sorted(entries) if e in insns}
    covered = set()
    for f in funcs.values():
        for b in f.blocks.values():
            covered.update(b)
    report = {
        'instructions': len(insns),
        'functions': len(funcs),
        'instructions_in_functions': len(covered),
        'functions_with_indirect_jumps': sum(1 for f in funcs.values() if f.indirect_jumps),
        'indirect_jumps': sum(f.indirect_jumps for f in funcs.values()),
        'indirect_calls': sum(f.indirect_calls for f in funcs.values()),
        'tail_jumps': sum(len(f.tail_jumps) for f in funcs.values()),
        'functions_without_return': sum(1 for f in funcs.values() if not f.returns),
        'dispatch_entries': len(dispatch),
        'dispatch_entries_not_function_entries': len(dispatch - set(funcs)),
        'ops': dict(sorted(((op, n) for op, n in __import__('collections').Counter(i.op for i in insns.values()).items()), key=lambda x: -x[1])),
    }
    a.report.parent.mkdir(parents=True, exist_ok=True)
    a.report.write_text(json.dumps(report, indent=1))
    print(json.dumps({k: v for k, v in report.items() if k != 'ops'}, indent=1))


if __name__ == '__main__':
    main()
