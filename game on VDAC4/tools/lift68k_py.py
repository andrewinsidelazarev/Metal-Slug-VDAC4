"""Metal Slug: код 68000 → функции Python (алгоритм без машины под ним).

Вход — разбор m68krecomp (recomp_ir.txt, см. tools/lift68k.py). Выход —
build/lift/mslug_code.py: каждая подпрограмма игры и BIOS — функция Python.

Что остаётся от 68000 и что нет:
  * регистры D0-D7/A0-A7 — переменные модуля d0..a7; флаги X N Z V C —
    переменные, которые вычисляются только там, где их потом читают
    (анализ живости по всей программе, через вызовы и возвраты);
  * сравнение и переход по нему сливаются в одно условие Python
    (`cmpi.b #10,x / bhi` → `if x > 10:`), флаги не заводятся вовсе;
  * JSR/BSR — прямой вызов функции Python, RTS — return; тактов, диспетчера
    и интерпретатора нет; чтения констант из ПЗУ подставлены числами;
  * адрес возврата всё же кладётся в стек ОЗУ: код Metal Slug снимает его
    сам (данные после JSR, переключение задач). Функция возвращает адрес,
    снятый RTS; если он не тот, что ждал вызывающий, вызывающий решает по
    указателю стека: тот же уровень — переход на адрес на месте, выше —
    раскрутка дальше (так работают сопрограммы-задачи игры);
  * прерывание кадра приходит в цикле ожидания кадра (idle) — там, где
    игра всё равно ничего не делает.
"""
import argparse
import re
from collections import defaultdict
from pathlib import Path
from lift68k import load, static_target
from prepare_roms import ROOT

X, N, Z, V, C = 16, 8, 4, 2, 1
NZVC = N | Z | V | C
ALL = 31
M32 = 0xFFFFFFFF
MASK = {1: 0xFF, 2: 0xFFFF, 4: M32}
MASKX = {1: '0xFF', 2: '0xFFFF', 4: '0xFFFFFFFF'}
SBX = {1: '0x80', 2: '0x8000', 4: '0x80000000'}
HIGH = {1: '0xFFFFFF00', 2: '0xFFFF0000'}        # что остаётся от Dn при записи байта/слова


REGN = ['d0', 'd1', 'd2', 'd3', 'd4', 'd5', 'd6', 'd7', 'a0', 'a1', 'a2', 'a3', 'a4', 'a5', 'a6',
        'X', 'N', 'Z', 'V', 'C']


def regs(mask):
    return [REGN[k] for k in range(20) if mask >> k & 1]


def fbits(f):
    """Маска флагов (X=16 N=8 Z=4 V=2 C=1) -> биты 15..19 рядом с регистрами."""
    return (f >> 4 & 1) << 15 | (f >> 3 & 1) << 16 | (f >> 2 & 1) << 17 | (f >> 1 & 1) << 18 | (f & 1) << 19


def hx(v):
    """Адрес — шестнадцатеричным числом, как в листинге 68000."""
    return f"0x{v:06X}" if v >= 0x10000 else str(v)
SB = {1: 0x80, 2: 0x8000, 4: 0x80000000}
BITS = {1: 8, 2: 16, 4: 32}
CC_USE = [0, 0, C | Z, C | Z, C, C, Z, Z, V, V, N, N, N | V, N | V, N | V | Z, N | V | Z]
CC_EXPR = ['True', 'False', '(not C and not Z)', '(C or Z)', '(not C)', 'C', '(not Z)', 'Z',
           '(not V)', 'V', '(not N)', 'N', '(N == V)', '(N != V)', '(not Z and N == V)', '(Z or N != V)']
JUMP = 0x80000000

LOGIC = {'and', 'andi', 'or', 'ori', 'eor', 'eori'}
DEAD_OPS = {'move', 'moveq', 'movea', 'lea', 'clr', 'ext', 'swap', 'add', 'addq', 'addi', 'sub', 'subq', 'subi',
            'and', 'andi', 'or', 'ori', 'eor', 'eori', 'not', 'neg', 'adda', 'suba', 'lsl', 'lsr', 'asl', 'asr',
            'rol', 'ror'}
ADDSUB = {'add', 'addi', 'addq', 'sub', 'subi', 'subq'}
SHIFTS = {'asl', 'asr', 'lsl', 'lsr', 'rol', 'ror', 'roxl', 'roxr'}
CMPS = {'cmp', 'cmpa', 'cmpi', 'cmpm'}


def flags_du(i):
    """(use, def): какие флаги инструкция читает и какие обязательно пишет."""
    op = i.op
    if op in ('move', 'moveq'):
        return (0, NZVC) if not (op == 'move' and i.dst.mode == 'an') else (0, 0)
    if op in ('addq', 'subq') and i.dst.mode == 'an':
        return 0, 0
    if op in ADDSUB or op == 'neg':
        return 0, ALL
    if op in ('addx', 'subx', 'negx'):
        return X | Z, X | N | V | C
    if op in CMPS:
        return 0, NZVC
    if op in LOGIC or op in ('not', 'tst', 'clr', 'ext', 'swap', 'mulu', 'muls', 'tas'):
        return 0, NZVC
    if op in ('divu', 'divs'):
        return N | Z | C, V
    if op == 'chk':
        return N, Z | V | C
    if op in ('abcd', 'sbcd'):
        return X | Z, X | C | V | N
    if op == 'nbcd':
        return X | Z, X | C | V | N
    if op in SHIFTS:
        if i.shift_reg and i.dst.mode == 'dn':
            return (X if op in ('asl', 'asr', 'lsl', 'lsr', 'roxl', 'roxr') else 0), NZVC
        if op in ('rol', 'ror'):
            return 0, NZVC
        if op in ('roxl', 'roxr'):
            return X, ALL
        return 0, ALL
    if op in ('btst', 'bchg', 'bclr', 'bset'):
        return 0, Z
    if op in ('scc', 'bcc', 'dbcc'):
        return CC_USE[i.cond], 0
    if op in ('ori_ccr', 'andi_ccr', 'eori_ccr', 'ori_sr', 'andi_sr', 'eori_sr', 'move_from_sr'):
        return ALL, (ALL if op != 'move_from_sr' else 0)
    if op in ('move_to_ccr', 'move_to_sr', 'rtr', 'rte'):
        return 0, ALL
    if op in ('trap', 'illegal', 'linea', 'linef', 'trapv', 'stop'):
        return ALL, 0
    return 0, 0


def succs_of(i):
    op = i.op
    if op in ('bra', 'bcc', 'dbcc'):
        return [i.target & 0xFFFFFF] + ([] if op == 'bra' else [i.next])
    if op == 'jmp':
        t = static_target(i.src)
        return [t] if t is not None else []
    if op in ('rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'):
        return []
    return [i.next]


def target_of(i):
    if i.op in ('bra', 'bcc', 'dbcc', 'bsr'):
        return i.target & 0xFFFFFF
    if i.op in ('jmp', 'jsr'):
        return static_target(i.src)
    return None


class Program:
    def __init__(self, insns, extra_entries=(), pointers=(), stops=()):
        self.ins = insns
        self.stops = set(stops)     # прыжки сюда — не в тело функции (возврат в планировщик)
        self.yields = set(stops)
        self.calls = set()
        for i in insns.values():
            if i.op in ('bsr', 'jsr'):
                t = target_of(i)
                if t is not None and t in insns:
                    self.calls.add(t)
        # Динамические входы: адреса кода, которые где-то хранятся как значения
        # (указатели в ПЗУ, LEA/PEA/MOVE #адрес) — туда можно прийти через JMP (An),
        # JSR (An) или RTS. Остальные метки переводчика — просто цели ветвлений.
        self.labels = {a for a in pointers if a in insns} | {a for a in extra_entries if a in insns}
        self.primaries = set(self.calls) | {a for a in extra_entries if a in insns} | set(self.labels)   # каждый вход по адресу — начало функции
        self.build_regions()

    def explore(self, entry, stops=None):
        """Тело функции: блоки, достижимые от entry, не заходя в другие функции.
        Точки возврата в планировщик (stops) принадлежат только планировщику —
        функции, которая вызывает задачу (JSR с возвратом в такую точку)."""
        ins = self.ins; seen = set(); work = [entry]; tails = set()
        if stops is None:
            stops = self.stops
        catcher = False
        while work:
            a = work.pop()
            if a in seen:
                continue
            if a not in ins:
                tails.add(a); continue
            if a != entry and a in self.primaries:
                tails.add(a); continue
            if a != entry and a in stops:
                tails.add(a); continue
            seen.add(a)
            i = ins[a]; op = i.op
            if op in ('jsr', 'bsr') and i.next in self.stops:
                catcher = True
            if op in ('bra', 'bcc', 'dbcc'):
                work.append(i.target & 0xFFFFFF)
                if op != 'bra':
                    work.append(i.next)
            elif op == 'jmp':
                t = static_target(i.src)
                if t is not None:
                    work.append(t)
            elif op in ('rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'):
                pass
            else:
                work.append(i.next)
        if catcher and stops:
            return self.explore(entry, stops=set())
        return seen, tails

    def build_regions(self):
        """Функции без общего кода: если кусок кода достижим из нескольких
        функций, его начало само становится функцией (переход туда — хвостовой)."""
        while True:
            self.regions = {}
            owners = defaultdict(int)
            for p in sorted(self.primaries):
                body, tails = self.explore(p)
                self.regions[p] = (body, tails)
                for a in body:
                    owners[a] += 1
            shared = {a for a, n in owners.items() if n > 1}
            new = set()
            for p, (body, _) in self.regions.items():
                for a in body:
                    if a in shared:
                        continue
                    i = self.ins[a]
                    for t in succs_of(i):
                        if t in shared:
                            new.add(t)
                if p in shared:
                    new.add(p)
            # Общий код, в который входят только из общего кода (кольцо): берём любой адрес.
            if shared and not new:
                new.add(min(shared))
            if not new:
                break
            self.primaries |= new
        covered = set()
        for body, _ in self.regions.values():
            covered |= body
        extra = sorted(self.labels - covered)
        if extra:
            self.primaries |= set(extra)
            self.build_regions_again = True
            return self.build_regions()

    # ---- возврат задачи в планировщик ----
    def find_yields(self):
        """Точки, куда задачи прыгают с любой глубины вызовов: код от них без
        ветвлений доходит до MOVEA.L (адрес),A7 — планировщик сам ставит стек.
        Такой прыжок — досрочный возврат функции задачи в планировщик."""
        ins = self.ins
        targets = set()
        for p, (body, tails) in self.regions.items():
            targets |= tails
        ys = set()
        for t in targets:
            a = t; n = 0
            while a in ins and n < 16:
                i = ins[a]; n += 1
                if i.op == 'movea' and i.dst.reg == 7 and i.src.mode == 'abs':
                    ys.add(t); break
                if i.op in ('bra', 'bcc', 'dbcc', 'jmp', 'jsr', 'bsr', 'rts', 'rte', 'rtr', 'trap'):
                    break
                if any(e.mode in ('an', 'ind', 'postinc', 'predec', 'd16', 'idx') and e.reg == 7 for e in (i.src, i.dst)):
                    break
                a = i.next
        self.yields = ys
        return ys

    # ---- стек: каким функциям адрес возврата не нужен ----
    def stack_effect(self, p):
        """Обходит функцию, следя за смещением A7 от входа (0 — адрес возврата).
        Возвращает множество хвостовых целей или None, если функция работает со
        стеком не как обычная подпрограмма: трогает адрес возврата или кадр
        вызывавшего, сохраняет/подменяет A7, возвращается с другим уровнем."""
        body, _ = self.regions[p]
        ins = self.ins
        if (body & self.labels) - {p}:
            return None                     # внутрь возвращаются задачи — нужен настоящий стек
        state = {p: (0, frozenset())}
        work = [p]; tails = set()

        def access(e, size, d):
            """Доступ к памяти через A7: (новое смещение, ок)."""
            if e.mode in ('idx', 'pcidx') and e.xreg == 15:
                return d, False
            if e.reg != 7 or e.mode not in ('ind', 'postinc', 'predec', 'd16', 'idx'):
                return d, True
            step = 2 if size == 1 else size
            m = e.mode
            if m == 'idx':
                return d, False
            if m == 'predec':
                d -= step; off = d
            elif m == 'postinc':
                off = d; d += step
            elif m == 'd16':
                off = d + e.disp
            else:
                off = d
            return d, off + size <= 0

        while work:
            a = work.pop()
            d, frame = state[a]
            frame = dict(frame)
            i = ins[a]; op = i.op; sz = i.size or 4
            ok = True
            src, dst = i.src, i.dst
            if op in ('rte', 'rtr', 'move_to_sr', 'move_to_usp', 'move_from_usp', 'stop', 'illegal', 'linea', 'linef'):
                return None
            if op == 'exg':
                for e in (src, dst):
                    if e.mode == 'an':
                        if e.reg == 7:
                            return None
                        frame.pop(e.reg, None)
            elif op == 'link':
                if src.reg == 7:
                    return None
                d -= 4; frame[src.reg] = d; d += i.data
            elif op == 'unlk':
                if src.reg not in frame:
                    return None
                d = frame.pop(src.reg) + 4
            elif op in ('lea', 'pea'):
                e = src
                if e.mode in ('idx', 'pcidx') and e.xreg == 15:
                    return None
                if e.reg == 7 and e.mode in ('ind', 'd16', 'idx', 'postinc', 'predec'):
                    if e.mode not in ('ind', 'd16'):
                        return None
                    off = d + (e.disp if e.mode == 'd16' else 0)
                    if op == 'lea' and dst.reg == 7:
                        d = off                         # lea d(a7),a7 — снять/отвести место
                    elif off >= 0:
                        return None                     # указатель на адрес возврата/кадр вызывавшего
                if op == 'pea':
                    d -= 4
                elif dst.reg != 7:
                    frame.pop(dst.reg, None)
                elif not (src.reg == 7 and src.mode in ('ind', 'd16')):
                    return None
            elif op in ('addq', 'subq', 'adda', 'suba') and dst.mode == 'an' and dst.reg == 7:
                if op in ('addq', 'subq'):
                    k = i.data
                elif src.mode == 'imm':
                    k = src.value & 0xFFFF if sz == 2 else src.value & M32
                    k = (k ^ 0x8000) - 0x8000 if sz == 2 else (k ^ 0x80000000) - 0x80000000
                else:
                    return None
                d += k if op in ('addq', 'adda') else -k
            elif op in ('movem_to_mem', 'movem_to_reg'):
                n = bin(i.reglist).count('1') * sz
                e = dst if op == 'movem_to_mem' else src
                if e.reg == 7 and e.mode in ('ind', 'postinc', 'predec', 'd16', 'idx'):
                    if e.mode == 'predec':
                        d -= n; off = d
                    elif e.mode == 'postinc':
                        off = d; d += n
                    elif e.mode == 'd16':
                        off = d + e.disp
                    elif e.mode == 'ind':
                        off = d
                    else:
                        return None
                    if off + n > 0:
                        return None
                if op == 'movem_to_reg':
                    if i.reglist & 0x8000 and not (e.reg == 7 and e.mode == 'postinc'):
                        return None
                    for k in range(8, 15):
                        if i.reglist & (1 << k):
                            frame.pop(k - 8, None)
                if e.mode in ('idx', 'pcidx') and e.xreg == 15:
                    return None
            elif op == 'jmp':
                t = static_target(src)
                if t is None:
                    return None
            elif op in ('jsr', 'bsr'):
                if src.reg == 7 and src.mode not in ('abs', 'pcd16', 'none', 'imm') or src.mode in ('idx', 'pcidx') and src.xreg == 15:
                    return None
            else:
                for e, is_dst in ((src, False), (dst, True)):
                    if e.mode == 'an' and e.reg == 7:
                        return None                     # значение A7 читается или пишется
                    if e.mode == 'none':
                        continue
                    d, ok = access(e, sz if op not in ('btst', 'bchg', 'bclr', 'bset', 'scc', 'tas', 'nbcd', 'abcd', 'sbcd') or e.mode == 'dn' else 1, d)
                    if not ok:
                        return None
                    if is_dst and e.mode in ('an', 'postinc', 'predec') and e.reg != 7:
                        frame.pop(e.reg, None)
                    if not is_dst and e.mode in ('postinc', 'predec') and e.reg != 7:
                        frame.pop(e.reg, None)
            if op == 'rts':
                if d != 0:
                    return None
                continue
            nexts = []
            if op in ('bra', 'bcc', 'dbcc'):
                nexts.append(i.target & 0xFFFFFF)
                if op != 'bra':
                    nexts.append(i.next)
            elif op == 'jmp':
                nexts.append(static_target(src))
            else:
                nexts.append(i.next)
            for t in nexts:
                if t not in body:
                    if t in self.yields:
                        continue                # возврат в планировщик: стек ставит он
                    if d != 0:
                        return None
                    tails.add(t); continue
                st = (d, frozenset(frame.items()))
                if t in state:
                    if state[t] != st:
                        return None
                else:
                    state[t] = st; work.append(t)
        return tails

    def classify_stack(self):
        """clean — функции, которые вызываются без адреса возврата в памяти."""
        tails = {}
        for p in self.regions:
            body = self.regions[p][0]
            if any(self.ins[a].op in ('jsr', 'bsr') and self.ins[a].next in self.yields for a in body):
                continue                        # планировщик: ловит возвраты задач
            t = self.stack_effect(p)
            if t is not None:
                tails[p] = t
        clean = set(tails)
        changed = True
        while changed:
            changed = False
            for p in list(clean):
                if any(t not in clean for t in tails[p]):
                    clean.discard(p); changed = True
        self.clean = clean
        self.clean_tails = tails
        # may_jump: обычная подпрограмма, которая может вернуть переход
        # (хвостовой или раскрутку стека из глубины), а не просто None.
        mj = set()
        callees = {}
        for p in clean:
            body, _ = self.regions[p]
            cs = set(); flag = False
            for a in body:
                i = self.ins[a]
                for t in local_succs_all(i):
                    if t not in body:
                        if t <= a:
                            flag = True         # цикл через функции — остаётся переходом
                        else:
                            cs.add(t)           # хвост вперёд — вызов с возвратом
                if i.op in ('jsr', 'bsr'):
                    t = target_of(i)
                    if t is None or t not in clean:
                        flag = True
                    else:
                        cs.add(t)
            callees[p] = cs
            if flag:
                mj.add(p)
        changed = True
        while changed:
            changed = False
            for p in clean - mj:
                if callees[p] & mj:
                    mj.add(p); changed = True
        self.may_jump = mj
        # сам по себе: переход назад через функции или хвост в такую же
        mji = set()
        for p in clean:
            body, _ = self.regions[p]
            for a in body:
                if any(t not in body and t <= a for t in local_succs_all(self.ins[a])):
                    mji.add(p); break
        changed = True
        while changed:
            changed = False
            for p in clean - mji:
                body, _ = self.regions[p]
                if any(t not in body and t in mji for a in body for t in local_succs_all(self.ins[a])):
                    mji.add(p); changed = True
        self.may_jump_self = mji
        return clean

    # ---- регистры: параметры, результаты и локальные переменные функций ----
    @staticmethod
    def rbit(kind, n):
        if kind == 'dn':
            return 1 << n
        if kind == 'an':
            return 0 if n == 7 else 1 << (8 + n)
        return 0

    def reg_du(self, i):
        """(use, must_def, may_def) по регистрам D0-D7/A0-A6 (A7 общий)."""
        op = i.op; sz = i.size or 4
        use = mdef = 0
        rb_ = self.rbit

        def base(e):
            u = d = 0
            if e.mode in ('ind', 'postinc', 'predec', 'd16', 'idx'):
                u |= rb_('an', e.reg)
                if e.mode in ('postinc', 'predec'):
                    d |= rb_('an', e.reg)
            if e.mode in ('idx', 'pcidx'):
                x = e.xreg
                u |= rb_('dn', x) if x < 8 else rb_('an', x - 8)
            return u, d

        def reg(e):
            return rb_(e.mode, e.reg) if e.mode in ('dn', 'an') else 0

        src, dst = i.src, i.dst
        su, sd = base(src)
        du, dd = base(dst)
        use |= su | du
        mdef |= sd | dd
        partial_def = 0      # запись части регистра: это и чтение
        if op in ('jsr', 'bsr', 'jmp', 'rts', 'rte', 'rtr', 'trap', 'trapv', 'stop', 'illegal', 'linea', 'linef',
                  'bra', 'bcc', 'nop', 'reset'):
            return use, mdef, mdef
        if op == 'movem_to_mem':
            for k in range(16):
                if i.reglist & (1 << k):
                    r = 15 - k if dst.mode == 'predec' else k
                    use |= rb_('dn', r) if r < 8 else rb_('an', r - 8)
            return use, mdef, mdef
        if op == 'movem_to_reg':
            for k in range(16):
                if i.reglist & (1 << k):
                    mdef |= rb_('dn', k) if k < 8 else rb_('an', k - 8)
            return use, mdef, mdef
        if op == 'exg':
            r = reg(src) | reg(dst)
            return use | r, mdef | r, mdef | r
        if op in ('link', 'unlk'):
            r = rb_('an', src.reg)
            return use | r, mdef | r, mdef | r
        if op == 'movep':
            r = rb_('dn', src.reg)
            use |= rb_('an', dst.reg)
            if i.data:
                use |= r
            else:
                use |= r if sz == 2 else 0
                mdef |= r
            return use, mdef, mdef
        if op == 'dbcc':
            r = rb_('dn', dst.reg)
            return use | r, mdef | r, mdef | r
        if op in ('move_to_ccr', 'move_to_sr', 'pea', 'move_to_usp'):
            return use | reg(src), mdef, mdef
        if op == 'move_from_usp':
            return use, mdef | reg(dst), mdef | reg(dst)
        if op == 'lea':
            return use, mdef | reg(dst), mdef | reg(dst)
        if op in ('cmp', 'cmpa', 'cmpi', 'cmpm', 'tst', 'btst', 'chk'):
            return use | reg(src) | reg(dst), mdef, mdef
        if op in ('move', 'moveq', 'movea', 'clr', 'scc', 'move_from_sr'):
            use |= reg(src)
            r = reg(dst)
            if dst.mode == 'dn' and op != 'moveq' and (op in ('scc',) or sz < 4) and op != 'movea':
                use |= r
            if op == 'scc' and dst.mode == 'dn':
                use |= r
            if op == 'move_from_sr' and dst.mode == 'dn':
                use |= r
            return use, mdef | r, mdef | r
        if op in SHIFTS and i.shift_reg:
            use |= rb_('dn', src.reg)
        else:
            use |= reg(src)
        r = reg(dst)
        if op in ('ext', 'swap'):
            r = rb_('dn', dst.reg)
        return use | r, mdef | r, mdef | r

    def reg_analysis(self, unwind=()):
        """Регистры функций. C — обычные подпрограммы, у которых регистры —
        параметры, результаты и локальные переменные. Для каждой функции:
        IN — какие регистры она читает до записи, MAYDEF — какие может изменить
        (для C — только результаты, остальное у неё своё). Вызов из C в функцию
        с общими регистрами: записать её IN в общие, после — прочитать то, что
        она меняет и что дальше нужно."""
        ins = self.ins
        ALLR = (1 << 15) - 1
        regions = self.regions
        C = set(self.clean) - self.may_jump_self - set(unwind)
        import os
        if os.environ.get('LIFT_C_RANGE'):       # отладка: только функции из диапазона адресов
            lo_, hi_ = (int(x, 16) for x in os.environ['LIFT_C_RANGE'].split('-'))
            C = {q for q in C if lo_ <= q < hi_}
        for p in list(C):
            for a in regions[p][0]:
                if ins[a].op in ('trap', 'trapv', 'stop', 'illegal', 'linea', 'linef', 'rte', 'rtr', 'chk',
                                 'move_to_usp', 'move_from_usp'):
                    C.discard(p); break
        dyn = {p for p in C if p in self.labels}
        for p, (body, tails) in regions.items():
            for t in tails:
                if t in C and (p not in self.clean or p in self.may_jump):
                    dyn.add(t)
        du = {}
        for body, _ in regions.values():
            for a in body:
                if a not in du:
                    du[a] = self.reg_du(ins[a])

        def succ_of(i):
            op = i.op
            if op in ('bra', 'bcc', 'dbcc'):
                return [i.target & 0xFFFFFF] + ([] if op == 'bra' else [i.next])
            if op == 'jmp':
                t = static_target(i.src)
                return [t] if t is not None else []
            if op in ('rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'):
                return []
            return [i.next]

        IN = {p: 0 for p in regions}
        MAY = {p: 0 for p in regions}
        OUT = {p: 0 for p in C}         # для вызываемых по адресу — всё, что меняют (ниже)
        self.reg_store = {}; self.reg_reload = {}
        porder = sorted(regions, reverse=True)      # хвосты вперёд — за один проход
        for rnd in range(1000):
            live_all = {}
            oldIN, oldMAY = dict(IN), dict(MAY)
            liveout = defaultdict(int)
            newIN = {}; newMAY = {}
            store = {}; reload = {}
            for p in porder:
                body = regions[p][0]
                inC = p in C
                live = {}
                order = sorted(body, reverse=True)

                def callee(t, a):
                    """(use, kill, may) вызова t; None — неизвестно."""
                    if t is None or t not in regions:
                        return ALLR, 0, ALLR
                    if t in C:
                        return IN[t], OUT[t], OUT[t]
                    return IN[t], 0, MAY[t]
                changed = True
                while changed:
                    changed = False
                    for a in order:
                        i = ins[a]; op = i.op
                        u, md, _ = du[a]
                        lo = 0
                        for t in succ_of(i):
                            if t in body:
                                lo |= live.get(t, 0)
                            elif t in self.yields:
                                lo |= 1 << 14          # планировщику нужен A6 (текущая задача)
                            else:
                                # хвостовой переход: как вызов t и возврат
                                cu, ck, _ = callee(t, a)
                                ret = (OUT[p] if inC else 0)
                                lo |= (ret & ~ck) | cu
                                if t in C:
                                    liveout[t] |= ret if inC else ALLR
                        if op == 'jmp' and static_target(i.src) is None:
                            lo |= ALLR
                        if op == 'rts':
                            lo |= OUT[p] if inC else 0
                        elif op in ('rte', 'rtr', 'trap', 'trapv', 'stop', 'illegal', 'linea', 'linef'):
                            lo |= ALLR
                        if op in ('jsr', 'bsr'):
                            cu, ck, _ = callee(target_of(i), a)
                            li = (lo & ~ck) | cu | u
                        else:
                            li = (lo & ~md) | u
                        if live.get(a) != li:
                            live[a] = li; changed = True
                m = 0
                for a in body:
                    i = ins[a]
                    if i.op in ('jsr', 'bsr'):
                        t = target_of(i)
                        _, _, cm = callee(t, a)
                        m |= cm
                        n = i.next
                        la = live.get(n, ALLR) if n in body else ALLR
                        if t in C:
                            liveout[t] |= la if inC else ALLR
                        elif inC:
                            store[a] = IN[t] if t in regions else ALLR
                            reload[a] = cm & la
                    else:
                        m |= du[a][2]
                    if i.op == 'jmp' and static_target(i.src) is None:
                        m |= ALLR
                    for t in succ_of(i):
                        if t not in body and t not in self.yields:
                            _, _, cm = callee(t, a)
                            # хвост: результат — всё, что t может изменить (не только её выходы)
                            m |= MAY[t] if t in C else cm
                            if inC and t not in C:
                                store[a] = IN[t] if t in regions else ALLR
                                reload[a] = cm & OUT[p]
                newIN[p] = live.get(p, 0)
                if inC:
                    live_all.update(live)
                newMAY[p] = m
                IN[p] |= newIN[p]; MAY[p] |= newMAY[p]       # сразу: следующие видят новое
            newOUT = {}
            for p in C:
                lo = ALLR if p in dyn else liveout.get(p, 0)
                newOUT[p] = (newMAY[p] & lo) | OUT[p]
            stable = newOUT == OUT and IN == oldIN and MAY == oldMAY
            OUT = newOUT
            self.reg_store, self.reg_reload = store, reload
            if stable:
                break
        else:
            raise RuntimeError("анализ регистров не сошёлся")
        print(f"анализ регистров: {rnd + 1} проходов")
        # Флаги: по их живости во всей программе (через вызовы и возвраты).
        ALLF = (1 << 20) - (1 << 15)
        fo = {p: 0 for p in C}
        changed = True
        while changed:
            changed = False
            for p in C:
                body = regions[p][0]
                m = 0       # и для вызываемых по адресу: живость флагов это уже учла
                for a in body:
                    i = ins[a]
                    if i.op == 'rts':
                        m |= fbits(self.live_out.get(a, ALL))
                    for t in succ_of(i):
                        if t not in body and t not in self.yields:
                            m |= fo.get(t, ALLF)
                if m != fo[p]:
                    fo[p] = m; changed = True
        for p in C:
            IN[p] |= fbits(self.live_in.get(p, ALL))
            OUT[p] |= fo[p]
        for a in list(store):
            i = ins[a]
            if i.op in ('jsr', 'bsr'):
                t = target_of(i)
                store[a] |= fbits(self.live_in.get(t, ALL)) if t is not None and t in self.live_in else ALLF
                reload[a] |= fbits(self.live_in.get(i.next, ALL))
            else:
                for t in succ_of(i):
                    if t in self.live_in and not any(t in regions[q][0] for q in ()):
                        pass
                p0 = next(q for q in C if a in regions[q][0])
                tt = [t for t in succ_of(i) if t not in regions[p0][0]]
                store[a] |= fbits(self.live_in.get(tt[0], ALL)) if tt and tt[0] in self.live_in else ALLF
                reload[a] |= fo[p0]
        self.reg_live = live_all          # живые регистры перед каждой инструкцией функций C
        self.reg_local = C
        self.reg_in = IN
        self.reg_out = OUT
        self.reg_may = MAY
        self.reg_dyn = dyn
        return C

    # ---- живость флагов по всей программе ----
    def liveness(self):
        ins = self.ins
        # Какие функции содержат каждый RTS; места возврата функций.
        rts_owner = defaultdict(set)
        tail_into = defaultdict(set)
        for p, (body, tails) in self.regions.items():
            for a in body:
                if ins[a].op in ('rts', 'rtr'):
                    rts_owner[a].add(p)
            for t in tails:
                if t in self.primaries:
                    tail_into[t].add(p)
        retsites = defaultdict(set); dyn = set(self.primaries - self.calls)
        # Функция с динамическим входом внутри (метка из таблицы/указателя): её RTS
        # может вернуть флаги вызывавшему через JSR (An) — там нужны все.
        for p, (body, _) in self.regions.items():
            if body & self.labels:
                dyn.add(p)
        for i in ins.values():
            if i.op in ('bsr', 'jsr'):
                t = target_of(i)
                if t is not None and t in self.regions:
                    retsites[t].add(i.next)
        # Хвостовой переход в функцию: её RTS возвращает туда же, куда звавшая.
        changed = True
        while changed:
            changed = False
            for f, srcs in tail_into.items():
                for s in srcs:
                    if not retsites[s] <= retsites[f]:
                        retsites[f] |= retsites[s]; changed = True
                    if s in dyn and f not in dyn:
                        dyn.add(f); changed = True
        self.live_in = {}
        live_in = defaultdict(int)
        preds = defaultdict(list)
        succ = {}
        code = set()
        for body, _ in self.regions.values():
            code |= body
        for a in code:
            i = ins[a]; op = i.op; s = []; extra = 0
            if op == 'bra':
                s = [i.target & 0xFFFFFF]
            elif op in ('bcc', 'dbcc'):
                s = [i.next, i.target & 0xFFFFFF]
            elif op == 'jmp':
                t = static_target(i.src)
                s = [t] if t is not None else []; extra = 0 if t is not None else ALL
            elif op in ('jsr', 'bsr'):
                t = target_of(i)
                s = [t] if t is not None else []; extra = 0 if t is not None else ALL
            elif op in ('rts', 'rtr'):
                owners = rts_owner.get(a, ())
                if not owners or any(o in dyn for o in owners):
                    extra = ALL
                for o in owners:
                    s.extend(retsites[o])
            elif op in ('rte', 'illegal', 'linea', 'linef'):
                s = []
            elif op in ('trap', 'stop'):
                s = [i.next]; extra = ALL
            else:
                s = [i.next]
            s = [x for x in s if x is not None]
            succ[a] = (s, extra)
            for x in s:
                preds[x].append(a)
        du = {a: flags_du(ins[a]) for a in code}
        self.live_out = {}
        work = list(code)
        inwork = set(work)
        live_out = defaultdict(int)
        while work:
            a = work.pop(); inwork.discard(a)
            s, extra = succ[a]
            lo = extra
            for x in s:
                lo |= live_in[x] if x in code else ALL
            use, d = du[a]
            li = use | (lo & ~d)
            live_out[a] = lo
            if li != live_in[a] or a not in self.live_in:
                live_in[a] = li
                self.live_in[a] = li
                for p in preds[a]:
                    if p not in inwork:
                        inwork.add(p); work.append(p)
        self.live_out = live_out
        self.flag_du = du
        import os
        if os.environ.get('LIFT_ALL_FLAGS'):
            # проверка: все флаги живы везде (и тогда нет слияний условий)
            self.live_out = defaultdict(lambda: ALL)


# ---------------------------------------------------------------- генератор

class Emitter:
    def __init__(self, prog):
        self.p = prog
        self.ins = prog.ins
        self.lines = []
        self.prom = None
        # Адресные регистры A0-A6 с известным на этом пути значением (после
        # LEA/MOVEA #адрес): обращения через них — прямо к ячейкам ОЗУ.
        self.known = {}
        self.fresh = set()

    def known_set(self, r, v):
        if r != 7:
            self.known[r] = v & M32
            self.fresh.add(r)

    @staticmethod
    def an_writes(i):
        """Адресные регистры, которые инструкция переписывает целиком."""
        op = i.op; w = set()
        if op in ('movea', 'lea', 'adda', 'suba', 'move_from_usp'):
            w.add(i.dst.reg)
        elif op in ('link', 'unlk'):
            w.add(i.src.reg)
        elif op == 'movem_to_reg':
            w |= {k - 8 for k in range(8, 16) if i.reglist & (1 << k)}
            if i.src.mode == 'postinc':
                w.add(i.src.reg)
        elif op == 'movem_to_mem' and i.dst.mode == 'predec':
            w.add(i.dst.reg)
        else:
            for e in (i.src, i.dst):
                if e is not None and e.mode == 'an' and e is i.dst:
                    w.add(e.reg)
            if op == 'exg':
                for e in (i.src, i.dst):
                    if e.mode == 'an':
                        w.add(e.reg)
        return w

    # ---- адреса и операнды ----
    def xreg(self, e):
        r = f"d{e.xreg}" if e.xreg < 8 else f"a{e.xreg - 8}"
        return r if e.xlong else f"((({r} & 0xFFFF) ^ 0x8000) - 0x8000)"

    def addr(self, e, size, out, mask=False):
        """Выражение адреса; побочные эффекты (An)+/-(An) — в out. Для доступа
        к памяти маска не нужна (rb/rw/... сами берут 24 бита адреса); mask —
        когда адрес становится значением регистра (LEA, PEA)."""
        step = 2 if size == 1 and e.reg == 7 else size
        m = e.mode
        k = self.known.get(e.reg) if m in ('ind', 'postinc', 'predec', 'd16', 'idx') else None
        if k is not None:
            if m == 'postinc':
                self.known[e.reg] = (k + step) & M32
                out.append(f"a{e.reg} = {hx(self.known[e.reg])}")
                return k
            if m == 'predec':
                k = (k - step) & M32
                self.known[e.reg] = k
                out.append(f"a{e.reg} = {hx(k)}")
                return k
            if m in ('ind', 'd16'):
                return (k + (e.disp or 0)) & M32 if m == 'd16' else k
            x = f"{hx((k + e.disp) & M32)} + {self.xreg(e)}"
            return f"({x}) & 0xFFFFFFFF" if mask else x
        if m == 'ind':
            return f"a{e.reg}"
        if m == 'postinc':
            out.append(f"_p = a{e.reg}; a{e.reg} = (_p + {step}) & 0xFFFFFFFF")
            return "_p"
        if m == 'predec':
            out.append(f"a{e.reg} = (a{e.reg} - {step}) & 0xFFFFFFFF")
            return f"a{e.reg}"
        if m == 'd16':
            if not e.disp:
                return f"a{e.reg}"
            x = f"a{e.reg} {'+' if e.disp > 0 else '-'} {abs(e.disp)}"
            return f"({x}) & 0xFFFFFFFF" if mask else x
        if m == 'idx':
            x = f"a{e.reg}{f' + {e.disp}' if e.disp > 0 else f' - {-e.disp}' if e.disp else ''} + {self.xreg(e)}"
            return f"({x}) & 0xFFFFFFFF" if mask else x
        if m in ('abs', 'pcd16'):
            return e.value & M32
        if m == 'pcidx':
            x = f"{hx(e.value & 0xFFFFFF)} + {self.xreg(e)}"
            return f"({x}) & 0xFFFFFFFF" if mask else x
        raise ValueError(m)

    def const_rom(self, a, size):
        a &= 0xFFFFFF
        if 0x80 <= a and a + size <= 0x100000:
            src, o = self.prom, a
        elif 0xC00000 <= a < 0xD00000:
            src, o = self.bios, a & 0x1FFFF
        else:
            return None
        return int.from_bytes(src[o:o + size], 'big')

    def read(self, size, a):
        if isinstance(a, int):
            v = self.const_rom(a, size)
            if v is not None:
                return str(v)
            a &= 0xFFFFFF
            if 0x100000 <= a < 0x110000 - size:
                o = a & 0xFFFF
                if size == 1:
                    return f"M[0x{o:04X}]"
                if size == 2:
                    return f"(M[0x{o:04X}] << 8 | M[0x{o + 1:04X}])"
                return f"(M[0x{o:04X}] << 24 | M[0x{o + 1:04X}] << 16 | M[0x{o + 2:04X}] << 8 | M[0x{o + 3:04X}])"
            return f"r{'bwl'[size // 2 if size < 4 else 2]}({hx(a)})"
        return f"r{'bwl'[size // 2 if size < 4 else 2]}({a})"

    def write(self, size, a, v, out):
        if isinstance(a, int):
            a &= 0xFFFFFF
            if 0x100000 <= a < 0x110000 - size:
                o = a & 0xFFFF
                if size == 1:
                    out.append(f"M[0x{o:04X}] = {v}"); return
                if v.isdigit():
                    w = int(v)
                    if size == 2:
                        out.append(f"M[0x{o:04X}] = {w >> 8}; M[0x{o + 1:04X}] = {w & 255}"); return
                    out.append(f"M[0x{o:04X}] = {w >> 24}; M[0x{o + 1:04X}] = {w >> 16 & 255}; "
                               f"M[0x{o + 2:04X}] = {w >> 8 & 255}; M[0x{o + 3:04X}] = {w & 255}")
                    return
                out.append(f"_w = {v}")
                if size == 2:
                    out.append(f"M[0x{o:04X}] = _w >> 8; M[0x{o + 1:04X}] = _w & 255"); return
                out.append(f"M[0x{o:04X}] = _w >> 24; M[0x{o + 1:04X}] = _w >> 16 & 255; M[0x{o + 2:04X}] = _w >> 8 & 255; M[0x{o + 3:04X}] = _w & 255")
                return
            a = hx(a)
        out.append(f"w{'bwl'[size // 2 if size < 4 else 2]}({a}, {v})")

    def src_value(self, e, size, out, var='_s', inline=False):
        """Значение операнда-источника как выражение. inline — чтение памяти
        подставляется прямо в выражение (в инструкции оно единственное)."""
        m = e.mode
        if m == 'dn':
            return f"d{e.reg}" if size == 4 else f"(d{e.reg} & {MASKX[size]})"
        if m == 'an':
            return f"a{e.reg}" if size == 4 else f"(a{e.reg} & {MASKX[size]})"
        if m == 'imm':
            return str(e.value & MASK[size])
        a = self.addr(e, size, out)
        if inline:
            return self.read(size, a)
        out.append(f"{var} = {self.read(size, a)}")
        return var

    def dst_read(self, e, size, out):
        """Читает операнд-приёмник для RMW; возвращает (значение, адрес-переменную)."""
        m = e.mode
        if m == 'dn':
            out.append(f"_d = d{e.reg}" + ("" if size == 4 else f" & {MASKX[size]}"))
            return '_d', None
        if m == 'an':
            out.append(f"_d = a{e.reg}")
            return '_d', None
        a = self.addr(e, size, out)
        if not isinstance(a, int):
            out.append(f"_ad = {a}"); a = '_ad'
        out.append(f"_d = {self.read(size, a)}")
        return '_d', a

    def store(self, e, size, v, a, out):
        m = e.mode
        if m == 'dn':
            if size == 4:
                out.append(f"d{e.reg} = {v}")
            else:
                out.append(f"d{e.reg} = d{e.reg} & {HIGH[size]} | {v}")
            return
        if m == 'an':
            out.append(f"a{e.reg} = {v}"); return
        self.write(size, a, v, out)

    def dst_write(self, e, size, v, out):
        """Пишет в приёмник, адрес которого ещё не вычислен."""
        if e.mode in ('dn', 'an'):
            self.store(e, size, v, None, out); return
        a = self.addr(e, size, out)
        self.write(size, a, v, out)

    # ---- флаги ----
    def nz(self, need, r, size, out):
        if need & N:
            out.append(f"N = {r} >> {BITS[size] - 1}")
        if need & Z:
            out.append(f"Z = {r} == 0")

    def logic_flags(self, need, r, size, out):
        self.nz(need, r, size, out)
        if need & V:
            out.append("V = 0")
        if need & C:
            out.append("C = 0")

    # ---- инструкция ----
    def insn(self, i, out, fuse):
        """Тело инструкции без управления потоком. fuse — условие сливается со
        следующим переходом: флаги не пишутся, нужные значения остаются в _d/_s/_r."""
        w = self.an_writes(i)
        self.fresh = set()
        self.insn_body(i, out, fuse)
        for r in w - self.fresh:
            self.known.pop(r, None)

    def insn_body(self, i, out, fuse):
        op = i.op; sz = i.size; need = 0 if fuse else (self.p.live_out[i.addr] & (self.p.flag_du[i.addr][1] | self.p.flag_du[i.addr][0]))
        if op == 'move':
            v = self.src_value(i.src, sz, out, '_r', inline=i.dst.mode in ('dn', 'an'))
            if v != '_r' and (need & (N | Z) or fuse):
                out.append(f"_r = {v}"); v = '_r'
            self.logic_flags(need, v, sz, out)
            if sz == 4 and i.dst.mode == 'predec':
                a = self.addr(i.dst, 4, out)
                out.append(f"ww(({a}) + 2, {v} & 0xFFFF); ww({a}, {v} >> 16)")
            else:
                self.dst_write(i.dst, sz, v, out)
        elif op == 'movea':
            v = self.src_value(i.src, sz, out, inline=True)
            if v.isdigit():
                k = int(v) if sz == 4 else ((int(v) ^ 0x8000) - 0x8000) & M32
                out.append(f"a{i.dst.reg} = {hx(k)}")
                self.known_set(i.dst.reg, k)
            else:
                out.append(f"a{i.dst.reg} = {v}" if sz == 4 else f"a{i.dst.reg} = (({v} ^ 0x8000) - 0x8000) & 0xFFFFFFFF")
        elif op == 'moveq':
            v = i.data & M32
            out.append(f"d{i.dst.reg} = {v}")
            if fuse:
                out.append(f"_r = {v}")
            self.logic_flags(need, str(v), 4, out)
        elif op == 'lea':
            a = self.addr(i.src, 4, out, mask=True)
            out.append(f"a{i.dst.reg} = {hx(a) if isinstance(a, int) else a}")
            if isinstance(a, int):
                self.known_set(i.dst.reg, a)
        elif op == 'pea':
            a = self.addr(i.src, 4, out, mask=True)
            out.append(f"push4({hx(a) if isinstance(a, int) else a})")
        elif op == 'clr':
            self.dst_write(i.dst, sz, '0', out)
            if fuse:
                out.append("_r = 0")
            if need & N: out.append("N = 0")
            if need & Z: out.append("Z = 1")
            if need & V: out.append("V = 0")
            if need & C: out.append("C = 0")
        elif op == 'ext' and not need and not fuse:
            r = i.dst.reg
            if sz == 2:
                out.append(f"d{r} = d{r} & 0xFFFF0000 | ((d{r} & 0xFF) ^ 0x80) - 0x80 & 0xFFFF")
            else:
                out.append(f"d{r} = ((d{r} & 0xFFFF) ^ 0x8000) - 0x8000 & 0xFFFFFFFF")
        elif op == 'ext':
            r = i.dst.reg
            if sz == 2:
                out.append(f"_r = ((d{r} & 0xFF) ^ 0x80) - 0x80 & 0xFFFF")
                out.append(f"d{r} = d{r} & 0xFFFF0000 | _r")
            else:
                out.append(f"_r = ((d{r} & 0xFFFF) ^ 0x8000) - 0x8000 & 0xFFFFFFFF")
                out.append(f"d{r} = _r")
            self.logic_flags(need, '_r', sz, out)
        elif op == 'swap':
            r = i.dst.reg
            out.append(f"d{r} = (d{r} >> 16 | d{r} << 16) & 0xFFFFFFFF")
            if fuse: out.append(f"_r = d{r}")
            self.logic_flags(need, f"d{r}", 4, out)
        elif op == 'exg':
            a = f"{'d' if i.src.mode == 'dn' else 'a'}{i.src.reg}"
            b = f"{'d' if i.dst.mode == 'dn' else 'a'}{i.dst.reg}"
            out.append(f"{a}, {b} = {b}, {a}")
        elif op == 'link':
            r = i.src.reg
            if r == 7:
                out.append("a7 = (a7 - 4) & 0xFFFFFFFF; wl(a7, a7)")
            else:
                out.append(f"push4(a{r}); a{r} = a7")
            out.append(f"a7 = (a7 + {i.data}) & 0xFFFFFFFF")
        elif op == 'unlk':
            r = i.src.reg
            out.append(f"a7 = a{r}; a{r} = pop4()")
        elif op == 'move_to_usp':
            out.append(f"set_usp(a{i.src.reg})")
        elif op == 'move_from_usp':
            out.append(f"a{i.dst.reg} = get_usp()")
        elif op == 'move_from_sr':
            self.dst_write(i.dst, 2, 'getsr(X, N, Z, V, C)', out)
        elif op == 'move_to_ccr':
            v = self.src_value(i.src, 2, out)
            out.append(f"X, N, Z, V, C = set_ccr({v})")
        elif op == 'move_to_sr':
            v = self.src_value(i.src, 2, out)
            out.append(f"X, N, Z, V, C = set_sr({v})")
        elif op in ('ori_ccr', 'andi_ccr', 'eori_ccr'):
            o = {'ori_ccr': '|', 'andi_ccr': '&', 'eori_ccr': '^'}[op]
            out.append(f"X, N, Z, V, C = set_ccr(getsr(X, N, Z, V, C) {o} {i.src.value & 0xFF})")
        elif op in ('ori_sr', 'andi_sr', 'eori_sr'):
            o = {'ori_sr': '|', 'andi_sr': '&', 'eori_sr': '^'}[op]
            out.append(f"X, N, Z, V, C = set_sr(getsr(X, N, Z, V, C) {o} {i.src.value & 0xFFFF})")
        elif op in ('add', 'sub', 'and', 'or', 'eor', 'addi', 'subi', 'andi', 'ori', 'eori', 'addq', 'subq'):
            if op in ('addq', 'subq') and i.dst.mode == 'an':
                out.append(f"a{i.dst.reg} = (a{i.dst.reg} {'+' if op == 'addq' else '-'} {i.data}) & 0xFFFFFFFF")
                return
            base = op.rstrip('iq') if op not in ('ori', 'eori', 'andi') else op[:-1]
            if not need and not fuse and i.dst.mode == 'dn':
                # Флаги никто не читает: одна строка вместо чтения-изменения-записи.
                r = i.dst.reg
                if op in ('add', 'sub', 'and', 'or'):
                    s = self.src_value(i.src, sz, out, inline=True)
                elif op == 'eor':
                    s = f"d{i.src.reg}" if sz == 4 else f"(d{i.src.reg} & {MASKX[sz]})"
                elif op in ('addq', 'subq'):
                    s = str(i.data)
                else:
                    s = str(i.src.value & MASK[sz])
                if base in ('and', 'or', 'eor'):
                    o = {'and': '&', 'or': '|', 'eor': '^'}[base]
                    if base == 'and' and sz < 4:
                        s = f"0x{int(HIGH[sz], 16) | int(s):08X}" if s.isdigit() else f"{HIGH[sz]} | {s}"
                    elif s.isdigit() and int(s) > 9:
                        s = f"0x{int(s):X}"
                    out.append(f"d{r} {o}= {s}")
                    return
                sign = '+' if base == 'add' else '-'
                if sz == 4:
                    out.append(f"d{r} = (d{r} {sign} {s}) & 0xFFFFFFFF")
                else:
                    out.append(f"d{r} = d{r} & {HIGH[sz]} | (d{r} {sign} {s}) & {MASKX[sz]}")
                return
            if op in ('add', 'sub', 'and', 'or') and i.dst.mode == 'dn':
                s = self.src_value(i.src, sz, out)
            elif op in ('add', 'sub', 'and', 'or', 'eor'):
                s = f"d{i.src.reg}" if sz == 4 else f"(d{i.src.reg} & {MASKX[sz]})"
            elif op in ('addq', 'subq'):
                s = str(i.data)
            else:
                s = str(i.src.value & MASK[sz])
            if s not in ('_s',) and not s.isdigit():
                out.append(f"_s = {s}"); s = '_s'
            d, a = self.dst_read(i.dst, sz, out)
            if base in ('and', 'or', 'eor'):
                o = {'and': '&', 'or': '|', 'eor': '^'}[base]
                out.append(f"_r = {d} {o} {s}")
                self.logic_flags(need, '_r', sz, out)
            elif base == 'add' and sz == 4:
                # 32 бита: перенос — результат меньше слагаемого (без чисел шире 32 бит)
                out.append(f"_r = ({d} + {s}) & 0xFFFFFFFF")
                if need & (X | C):
                    out.append(f"C = _r < {d}" + ("; X = C" if need & X else ""))
                if need & V:
                    out.append(f"V = (({s} ^ _r) & ({d} ^ _r)) >> {BITS[sz] - 1} & 1")
                self.nz(need, '_r', sz, out)
            elif base == 'add':
                out.append(f"_r = {d} + {s}")
                if need & (X | C):
                    out.append(f"C = _r >> {BITS[sz]}" + ("; X = C" if need & X else ""))
                out.append(f"_r &= {MASKX[sz]}")
                if need & V:
                    out.append(f"V = (({s} ^ _r) & ({d} ^ _r)) >> {BITS[sz] - 1} & 1")
                self.nz(need, '_r', sz, out)
            else:
                out.append(f"_r = ({d} - {s}) & {MASKX[sz]}")
                if need & (X | C):
                    out.append(f"C = {s} > {d}" + ("; X = C" if need & X else ""))
                if need & V:
                    out.append(f"V = (({s} ^ {d}) & (_r ^ {d})) >> {BITS[sz] - 1} & 1")
                self.nz(need, '_r', sz, out)
            if fuse:
                out.append(f"_s = {s}") if s != '_s' else None
            self.store(i.dst, sz, '_r', a, out)
        elif op in ('adda', 'suba'):
            s = self.src_value(i.src, sz, out, inline=True)
            if sz == 2:
                s = f"((({s}) ^ 0x8000) - 0x8000)"
            out.append(f"a{i.dst.reg} = (a{i.dst.reg} {'+' if op == 'adda' else '-'} {s}) & 0xFFFFFFFF")
        elif op in ('cmp', 'cmpa', 'cmpi') and fuse:
            # Сравнение сливается с переходом: операнды — прямо в условие
            # (каждый входит в условие один раз, доступ к памяти один).
            if op == 'cmp':
                s = self.src_value(i.src, sz, out, inline=True)
                d = f"d{i.dst.reg}" if sz == 4 else f"(d{i.dst.reg} & {MASKX[sz]})"
            elif op == 'cmpa':
                s = self.src_value(i.src, sz, out, inline=True)
                if sz == 2:
                    s = f"((({s}) ^ 0x8000) - 0x8000 & 0xFFFFFFFF)"
                d = f"a{i.dst.reg}"; sz = 4
            else:
                s = str(i.src.value & MASK[sz])
                d = self.src_value(i.dst, sz, out, inline=True)
            self.fused_ops = {'d': d, 's': s}
            self.fused_size = sz
        elif op == 'tst' and fuse:
            self.fused_ops = {'r': self.src_value(i.dst, sz, out, inline=True)}
        elif op in ('cmp', 'cmpa', 'cmpi', 'cmpm'):
            if op == 'cmp':
                s = self.src_value(i.src, sz, out); d = f"d{i.dst.reg}" if sz == 4 else f"(d{i.dst.reg} & {MASKX[sz]})"
            elif op == 'cmpa':
                s = self.src_value(i.src, sz, out)
                if sz == 2:
                    s = f"((({s}) ^ 0x8000) - 0x8000 & 0xFFFFFFFF)"
                d = f"a{i.dst.reg}"; sz = 4
            elif op == 'cmpi':
                s = str(i.src.value & MASK[sz])
                d, _ = self.dst_read(i.dst, sz, out)
            else:
                s = self.src_value(i.src, sz, out)
                if s != '_s':
                    out.append(f"_s = {s}"); s = '_s'
                d, _ = self.dst_read(i.dst, sz, out)
            if fuse:
                if s != '_s':
                    out.append(f"_s = {s}")
                if d != '_d':
                    out.append(f"_d = {d}")
                self.fused_size = sz
                return
            if need:
                out.append(f"_r = ({d} - {s}) & {MASKX[sz]}")
                if need & C: out.append(f"C = {s} > {d}")
                if need & V: out.append(f"V = (({s} ^ {d}) & (_r ^ {d})) >> {BITS[sz] - 1} & 1")
                self.nz(need, '_r', sz, out)
        elif op in ('addx', 'subx'):
            s = self.src_value(i.src, sz, out)
            if s != '_s':
                out.append(f"_s = {s}")
            d, a = self.dst_read(i.dst, sz, out)
            out.append(f"_r, X, N, Z, V, C = {'addx' if op == 'addx' else 'subx'}(_s, {d}, {BITS[sz]}, X, Z)")
            self.store(i.dst, sz, '_r', a, out)
        elif op in ('neg', 'not') and not need and not fuse and i.dst.mode == 'dn':
            r = i.dst.reg
            if op == 'not':
                out.append(f"d{r} ^= {MASKX[sz]}")
            elif sz == 4:
                out.append(f"d{r} = -d{r} & 0xFFFFFFFF")
            else:
                out.append(f"d{r} = d{r} & {HIGH[sz]} | -d{r} & {MASKX[sz]}")
        elif op in ('neg', 'negx', 'not'):
            d, a = self.dst_read(i.dst, sz, out)
            if op == 'not':
                out.append(f"_r = {d} ^ {MASKX[sz]}")
                self.logic_flags(need, '_r', sz, out)
            elif op == 'neg':
                out.append(f"_r = (-{d}) & {MASKX[sz]}")
                if need & (X | C): out.append(f"C = {d} != 0" + ("; X = C" if need & X else ""))
                if need & V: out.append(f"V = ({d} & _r) >> {BITS[sz] - 1} & 1")
                self.nz(need, '_r', sz, out)
            else:
                out.append(f"_r, X, N, Z, V, C = subx({d}, 0, {BITS[sz]}, X, Z)")
            self.store(i.dst, sz, '_r', a, out)
        elif op == 'tst':
            d, _ = self.dst_read(i.dst, sz, out)
            if fuse:
                out.append(f"_r = {d}")
                return
            self.logic_flags(need, d, sz, out)
        elif op == 'tas':
            d, a = self.dst_read(i.dst, 1, out)
            self.logic_flags(need, d, 1, out)
            self.store(i.dst, 1, f"{d} | 0x80", a, out)
        elif op in ('mulu', 'muls'):
            s = self.src_value(i.src, 2, out, inline=True)
            r = i.dst.reg
            if op == 'mulu':
                out.append(f"d{r} = {s} * (d{r} & 0xFFFF)")
            else:
                out.append(f"d{r} = ((({s}) ^ 0x8000) - 0x8000) * (((d{r} & 0xFFFF) ^ 0x8000) - 0x8000) & 0xFFFFFFFF")
            self.logic_flags(need, f"d{r}", 4, out)
        elif op in ('divu', 'divs'):
            s = self.src_value(i.src, 2, out, inline=True)
            out.append(f"d{i.dst.reg}, N, Z, V, C = {op}({s}, d{i.dst.reg}, N, Z, C)")
        elif op == 'chk':
            s = self.src_value(i.src, 2, out)
            out.append(f"chk({s}, d{i.dst.reg} & 0xFFFF, {i.next})")
        elif op in ('abcd', 'sbcd'):
            s = self.src_value(i.src, 1, out)
            if s != '_s':
                out.append(f"_s = {s}")
            d, a = self.dst_read(i.dst, 1, out)
            out.append(f"_r, X, N, Z, V, C = {op}(_s, {d}, X, Z)")
            self.store(i.dst, 1, '_r', a, out)
        elif op == 'nbcd':
            d, a = self.dst_read(i.dst, 1, out)
            out.append(f"_r, X, N, Z, V, C = nbcd({d}, X, Z)")
            sub = []
            self.store(i.dst, 1, '_r', a, sub)
            out.append("if _r is not None:")
            out.extend('    ' + s for s in sub)
        elif op in SHIFTS:
            if i.dst.mode not in ('dn',):
                d, a = self.dst_read(i.dst, 2, out)
                out.append(f"_r, {self.sh_flags(op)} = sh_{op}({d}, 1, 16{self.sh_x(i)})")
                self.store(i.dst, 2, '_r', a, out)
                return
            r = i.dst.reg
            n = f"(d{i.src.reg} & 63)" if i.shift_reg else str(i.data)
            d = f"d{r}" if sz == 4 else f"(d{r} & {MASKX[sz]})"
            fast = None
            if not i.shift_reg and not need:
                k = i.data
                if op in ('lsl', 'asl'):
                    fast = f"({d} << {k}) & {MASKX[sz]}"
                elif op == 'lsr':
                    fast = f"{d} >> {k}"
                elif op == 'asr' and sz == 4:
                    fast = f"asr32({d}, {k})"       # знаковый сдвиг 32-битного числа
                elif op == 'asr':
                    fast = f"(({d} ^ {SBX[sz]}) - {SBX[sz]} >> {k}) & {MASKX[sz]}"
                elif op == 'rol':
                    k %= BITS[sz]
                    fast = f"({d} << {k} | {d} >> {BITS[sz] - k}) & {MASKX[sz]}" if k else d
                elif op == 'ror':
                    k %= BITS[sz]
                    fast = f"({d} >> {k} | {d} << {BITS[sz] - k}) & {MASKX[sz]}" if k else d
            if fast:
                self.store(i.dst, sz, fast if sz == 4 else f"({fast})", None, out)
            else:
                out.append(f"_r, {self.sh_flags(op)} = sh_{op}({d}, {n}, {BITS[sz]}{self.sh_x(i)})")
                self.store(i.dst, sz, '_r', None, out)
        elif op in ('btst', 'bchg', 'bclr', 'bset'):
            mask = 31 if i.dst.mode == 'dn' else 7
            bit = f"(d{i.src.reg} & {mask})" if i.src.mode == 'dn' else str(i.src.value & mask)
            s = 4 if i.dst.mode == 'dn' else 1
            if i.dst.mode == 'dn':
                d, a = f"d{i.dst.reg}", None
            else:
                d, a = self.dst_read(i.dst, s, out)
            if bit.isdigit():
                m = str(1 << int(bit))
            else:
                out.append(f"_m = 1 << {bit}"); m = '_m'
            if fuse:
                out.append(f"_r = {d} & {m}")
            elif need & Z:
                out.append(f"Z = not ({d} & {m})")
            if op != 'btst':
                f = {'bchg': f"{d} ^ {m}", 'bclr': f"{d} & ~{m} & {MASKX[s]}", 'bset': f"{d} | {m}"}[op]
                self.store(i.dst, s, f, a, out)
        elif op == 'movep':
            out.append(f"_a = (a{i.dst.reg} + {i.dst.disp}) & 0xFFFFFFFF")
            r = i.src.reg
            if i.data:
                if sz == 4:
                    out.append(f"wb(_a, d{r} >> 24); wb(_a + 2, d{r} >> 16 & 255); wb(_a + 4, d{r} >> 8 & 255); wb(_a + 6, d{r} & 255)")
                else:
                    out.append(f"wb(_a, d{r} >> 8 & 255); wb(_a + 2, d{r} & 255)")
            else:
                if sz == 4:
                    out.append(f"d{r} = rb(_a) << 24 | rb(_a + 2) << 16 | rb(_a + 4) << 8 | rb(_a + 6)")
                else:
                    out.append(f"d{r} = d{r} & 0xFFFF0000 | rb(_a) << 8 | rb(_a + 2)")
        elif op == 'movem_to_mem':
            regs = [k for k in range(16) if i.reglist & (1 << k)]
            if i.dst.mode == 'predec':
                out.append(f"_a = a{i.dst.reg}")
                for k in regs:
                    r = 15 - k
                    name = f"{'d' if r < 8 else 'a'}{r & 7}"
                    if sz == 4:
                        out.append(f"_a -= 4; ww(_a + 2, {name} & 0xFFFF); ww(_a, {name} >> 16)")
                    else:
                        out.append(f"_a -= 2; ww(_a, {name} & 0xFFFF)")
                out.append(f"a{i.dst.reg} = _a & 0xFFFFFFFF")
            else:
                a = self.addr(i.dst, sz, out)
                out.append(f"_a = {a}")
                for k in regs:
                    name = f"{'d' if k < 8 else 'a'}{k & 7}"
                    out.append(f"w{'w' if sz == 2 else 'l'}(_a, {name}{' & 0xFFFF' if sz == 2 else ''}); _a += {sz}")
        elif op == 'movem_to_reg':
            regs = [k for k in range(16) if i.reglist & (1 << k)]
            if i.src.mode == 'postinc':
                out.append(f"_a = a{i.src.reg}")
            else:
                out.append(f"_a = {self.addr(i.src, sz, out)}")
            for k in regs:
                name = f"{'d' if k < 8 else 'a'}{k & 7}"
                if sz == 2:
                    out.append(f"{name} = ((rw(_a) ^ 0x8000) - 0x8000) & 0xFFFFFFFF; _a += 2")
                else:
                    out.append(f"{name} = rl(_a); _a += 4")
            if i.src.mode == 'postinc':
                out.append(f"a{i.src.reg} = _a & 0xFFFFFFFF")
        elif op == 'scc':
            self.dst_write(i.dst, 1, f"(255 if {CC_EXPR[i.cond]} else 0)", out)
        elif op in ('nop', 'reset'):
            pass
        else:
            raise ValueError(f"нет перевода для {op} в {i.addr:06X}")

    @staticmethod
    def sh_flags(op):
        return "N, Z, V, C" if op in ('rol', 'ror') else "X, N, Z, V, C"

    def sh_x(self, i):
        """X на вход сдвига — когда он читается (сдвиг на регистр, ROXL/ROXR)."""
        if i.op in ('rol', 'ror'):
            return ''
        return ', X' if flags_du(i)[0] & X else ''

    # ---- условие перехода, слитое с предыдущей инструкцией ----
    @staticmethod
    def fused_cond(prod, cond, sz, ops=None):
        op = prod.op
        sb = SBX[sz]; mk = MASKX[sz]
        ops = ops or {}
        if op in CMPS or op in ('sub', 'subi', 'subq'):
            d, s = ops.get('d', '_d'), ops.get('s', '_s')
            e = {2: f"{d} > {s}", 3: f"{d} <= {s}", 4: f"{d} >= {s}", 5: f"{d} < {s}",
                 6: f"{d} != {s}", 7: f"{d} == {s}",
                 12: f"({d} ^ {sb}) >= ({s} ^ {sb})", 13: f"({d} ^ {sb}) < ({s} ^ {sb})",
                 14: f"({d} ^ {sb}) > ({s} ^ {sb})", 15: f"({d} ^ {sb}) <= ({s} ^ {sb})",
                 10: f"(({d} - {s}) & {mk}) < {sb}", 11: f"(({d} - {s}) & {mk}) >= {sb}"}
            return e.get(cond)
        if op in ('btst', 'bchg', 'bclr', 'bset'):
            return {6: '_r != 0', 7: '_r == 0'}.get(cond)
        r = ops.get('r', '_r')
        e = {0: 'True', 1: 'False', 2: f"{r} != 0", 3: f"{r} == 0", 4: 'True', 5: 'False',
             6: f"{r} != 0", 7: f"{r} == 0", 8: 'True', 9: 'False', 10: f"{r} < {sb}", 11: f"{r} >= {sb}",
             12: f"{r} < {sb}", 13: f"{r} >= {sb}", 14: f"0 < {r} < {sb}", 15: f"({r} == 0 or {r} >= {sb})"}
        return e.get(cond)

    FUSABLE = CMPS | {'tst', 'move', 'moveq', 'clr', 'and', 'andi', 'or', 'ori', 'eor', 'eori', 'not',
                      'ext', 'swap', 'btst', 'bchg', 'bclr', 'bset', 'sub', 'subi', 'subq'}


class Relabel(Exception):
    pass


class Unstructured(Exception):
    """Функцию не уложить в if/while — для неё остаётся диспетчер меток."""


MAX_INDENT = 4 * 80     # Python: не глубже 100 уровней отступа
MAX_LOOPS = 18          # и не больше 20 вложенных циклов


class Ctx:
    """Где мы в структурном коде: самый внутренний цикл и точка слияния,
    к которой код просто «выпадает» в конце if/else."""
    __slots__ = ('loop', 'stop', 'depth')

    def __init__(self, loop=None, stop=None, depth=0):
        self.loop, self.stop, self.depth = loop, stop, depth


class Loop:
    __slots__ = ('header', 'body', 'follow')


def local_succs(i, body):
    op = i.op
    if op in ('bra', 'bcc', 'dbcc'):
        s = [i.target & 0xFFFFFF] + ([] if op == 'bra' else [i.next])
    elif op == 'jmp':
        t = static_target(i.src)
        s = [t] if t is not None else []
    elif op in ('rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'):
        s = []
    else:
        s = [i.next]
    return [t for t in s if t in body]


def local_succs_all(i):
    op = i.op
    if op in ('bra', 'bcc', 'dbcc'):
        return [i.target & 0xFFFFFF] + ([] if op == 'bra' else [i.next])
    if op == 'jmp':
        t = static_target(i.src)
        return [t] if t is not None else []
    if op in ('rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'):
        return []
    return [i.next]


class Flow:
    """Граф функции: доминаторы, циклы, точки слияния, короткие концовки."""

    def __init__(self, entry, body, ins, extend=False):
        succ = {a: local_succs(ins[a], body) for a in body}
        preds = defaultdict(set)
        for a, ss in succ.items():
            for t in ss:
                preds[t].add(a)
        order = []; seen = {entry}; stack = [(entry, iter(succ[entry]))]
        while stack:
            n, it = stack[-1]
            for s in it:
                if s not in seen:
                    seen.add(s); stack.append((s, iter(succ[s]))); break
            else:
                stack.pop(); order.append(n)
        order.reverse()
        if len(order) != len(body):
            raise Unstructured(1)
        rpo = {n: k for k, n in enumerate(order)}
        idom = {entry: entry}
        changed = True
        while changed:
            changed = False
            for n in order[1:]:
                new = None
                for q in preds[n]:
                    if q not in idom:
                        continue
                    if new is None:
                        new = q; continue
                    x, y = q, new
                    while x != y:
                        while rpo[x] > rpo[y]: x = idom[x]
                        while rpo[y] > rpo[x]: y = idom[y]
                    new = x
                if idom.get(n) != new:
                    idom[n] = new; changed = True

        def dom(h, n):
            while n != h:
                m = idom[n]
                if m == n:
                    return False
                n = m
            return True

        back = defaultdict(set)
        fwd = defaultdict(set)
        for a in order:
            for t in succ[a]:
                if rpo[t] <= rpo[a]:
                    if not dom(t, a):
                        raise Unstructured(2)          # несводимый граф
                    back[t].add(a)
                else:
                    fwd[t].add(a)
        # Короткая концовка (RTS, хвостовой переход) — повторяется в каждом месте,
        # откуда в неё прыгают, а не становится точкой слияния.
        # extend: и короткий кусок без ветвлений, который течёт в другую точку
        # слияния (`if (a || b) call(); ...` — вызов повторяется в обеих ветках).
        dup = set()
        for t in order:
            a = t; n = 0; ok = False; seen_c = set()
            while n < 8 and a not in seen_c and a not in back:
                seen_c.add(a); i = ins[a]; op = i.op; n += 1
                if op in ('rts', 'rtr', 'rte'):
                    ok = True; break
                if op in ('bcc', 'dbcc', 'trap', 'trapv', 'stop', 'illegal', 'linea', 'linef'):
                    break
                if op in ('jsr', 'bsr') and not extend:
                    break
                s = succ[a]
                if not s:
                    ok = True; break
                if extend and len(fwd[s[0]]) >= 2:
                    ok = True; break
                a = s[0]
            if ok:
                dup.add(t)
        loops = {}
        for h, latches in back.items():
            lb = {h}; work = list(latches)
            while work:
                x = work.pop()
                if x in lb:
                    continue
                lb.add(x); work.extend(preds[x])
            L = Loop(); L.header = h; L.body = lb
            exits = {t for x in lb for t in succ[x] if t not in lb and t not in dup}
            hard = [t for t in exits if len(fwd[t]) != 1 or not fwd[t] <= lb]
            if len(hard) > 1:
                raise Unstructured(3)
            L.follow = hard[0] if hard else (max(exits, key=rpo.get) if exits else None)
            loops[h] = L
        merges = defaultdict(list)
        for t in order:
            if len(fwd[t]) >= 2 and t not in dup:
                merges[idom[t]].append(t)
        self.fwd, self.loops, self.merges, self.dup = fwd, loops, merges, dup


def generate(prog, out_path, prom, bios, idle_heads):
    em = Emitter(prog); em.prom = prom; em.bios = bios
    ins = prog.ins
    lines = [PRELUDE]
    entry_table = []
    regions = prog.regions
    used_masks = set()
    stats = defaultdict(int)
    for p in sorted(regions):
        body, tails = regions[p]
        body_sorted = sorted(body)
        # Лидеры блоков и предшественники внутри функции.
        leaders = {p}
        preds = defaultdict(set)
        for a in body_sorted:
            i = ins[a]; op = i.op
            succs = []
            if op in ('bra', 'bcc', 'dbcc'):
                succs.append(i.target & 0xFFFFFF)
                if op != 'bra':
                    succs.append(i.next)
            elif op == 'jmp':
                t = static_target(i.src)
                if t is not None:
                    succs.append(t)
            elif op in ('rts', 'rte', 'rtr', 'illegal', 'linea', 'linef'):
                pass
            else:
                succs.append(i.next)
            for t in succs:
                if t in body:
                    preds[t].add(a)
                    if op in ('bra', 'bcc', 'dbcc', 'jmp'):
                        leaders.add(t)
            if op in ('bcc', 'dbcc') and i.next in body:
                leaders.add(i.next)
        for a in body:
            if a in prog.labels or a in idle_heads:
                leaders.add(a)
        # Метка нужна: вход, динамический вход, несколько предшественников, обратный переход.
        labelled = {p} | {a for a in leaders if len(preds[a]) != 1 or a in prog.labels or a in idle_heads}
        for a in leaders:
            if any(q >= a for q in preds[a]):
                labelled.add(a)
        name = f"f_{p:06X}"
        Lname = f"L_{p:06X}"
        fclean = p in prog.clean
        freg = p in prog.reg_local
        body_lines = []
        st = type('St', (), {})()
        st.flow = None
        st.emitted = set()

        def sync_call(a, t, n, ind, tail=False):
            """Вызов из функции с локальными регистрами в функцию с общими."""
            st = prog.reg_store.get(a, (1 << 20) - 1)
            if st:
                used_masks.add(st)
                body_lines.append(ind + f"_st_{st:04X}({', '.join(regs(st))})")
            if t is not None and t in prog.clean and t not in prog.may_jump:
                body_lines.append(ind + f"f_{t:06X}()")
            elif t is not None and t in prog.clean:
                body_lines.append(ind + f"_s7 = a7; _r = f_{t:06X}()")
                body_lines.append(ind + "if _r is not None and (_r := jumps(_r, _s7)) is not None: raise Unwound(_r)")
            else:
                call = f"f_{t:06X}()" if t is not None and t in regions else ("CALL(_t)" if t is None else f"CALL({hx(t)})")
                body_lines.append(ind + f"_s7 = a7; push4({hx(n)}); _r = {call}")
                body_lines.append(ind + f"if _r != {hx(n)} and (_r := settle(_r, {hx(n)}, _s7)) != {hx(n)}: raise Unwound(_r)")
            rl_ = prog.reg_reload.get(a, (1 << 20) - 1)
            if rl_:
                used_masks.add(rl_)
                body_lines.append(ind + f"{', '.join(regs(rl_))} = _ld_{rl_:04X}()" if bin(rl_).count('1') > 1
                                  else ind + f"{regs(rl_)[0]} = _ld_{rl_:04X}()")

        def dead_store(i):
            """Запись в регистр, который дальше никто не читает, без других следствий."""
            if i.op not in DEAD_OPS or i.dst.mode not in ('dn', 'an') or (i.dst.mode == 'an' and i.dst.reg == 7):
                return False
            if i.op == 'lea':
                if i.src.mode not in ('ind', 'd16', 'abs', 'pcd16', 'idx', 'pcidx'):
                    return False
            elif i.src.mode not in ('dn', 'an', 'imm', 'none'):
                return False
            if i.src.mode == 'an' and i.src.reg == 7 or i.next not in body:
                return False
            if prog.live_out[i.addr] & prog.flag_du[i.addr][1]:
                return False                    # флаги этой инструкции кому-то нужны
            r = prog.rbit(i.dst.mode, i.dst.reg)
            return not prog.reg_live.get(i.next, (1 << 15) - 1) & r

        def wait(kind, t, ind):
            """Ожидание кадра (idle) или сторож долгого цикла (watchdog)."""
            if fclean:
                body_lines.append(ind + f"if {kind}({hx(t)}) != {hx(t)}: raise Redirect({hx(t)})")
            else:
                body_lines.append(ind + f"_r = {kind}({hx(t)})")
                body_lines.append(ind + f"if _r != {hx(t)}: return JUMP | _r")

        def tail(t, cur, ind):
            """Переход за пределы функции (хвостовой); назад — с ожиданием кадра."""
            if t in prog.yields:
                # задача досрочно возвращается в планировщик (стек он поставит сам)
                if freg:
                    used_masks.add(1 << 14)
                    body_lines.append(ind + "_st_4000(a6)")
                body_lines.append(ind + f"raise Yield({hx(t)})")
                return
            if fclean and cur is not None and t > cur and t in prog.clean and t not in idle_heads:
                # хвост вперёд в обычную подпрограмму — вызов с возвратом её результата
                if freg and t not in prog.reg_local:
                    sync_call(cur, t, None, ind)
                    mine = regs(prog.reg_out[p])
                    body_lines.append(ind + ("return " + ', '.join(mine) if mine else "return"))
                    return
                if t in prog.reg_local:
                    args = ', '.join(regs(prog.reg_in[t]))
                    outs = regs(prog.reg_out[t])
                    body_lines.append(ind + (', '.join(outs) + ' = ' if outs else '') + f"f_{t:06X}({args})")
                    if freg:
                        mine = regs(prog.reg_out[p])
                        body_lines.append(ind + ("return " + ', '.join(mine) if mine else "return"))
                    else:
                        body_lines.append(ind + "return")
                else:
                    body_lines.append(ind + f"return f_{t:06X}()")
                return
            if t in idle_heads:
                wait('idle', t, ind)
            elif cur is not None and t <= cur:
                body_lines.append(ind + "_T[0] += 1")
                body_lines.append(ind + "if _T[0] > LIMIT:")
                wait('watchdog', t, ind + '    ')
            body_lines.append(ind + f"return 0x{JUMP | t:08X}")

        # ---- диспетчер меток (функции, которые не уложить в if/while) ----
        def goto(t, cur, ind, chain):
            """Переход на t из инструкции cur."""
            if t not in body:
                tail(t, cur, ind)
                return
            if t in labelled:
                if t <= cur and fclean:
                    if t in idle_heads:
                        wait('idle', t, ind)
                    else:
                        body_lines.append(ind + "_T[0] += 1")
                        body_lines.append(ind + "if _T[0] > LIMIT:")
                        wait('watchdog', t, ind + '    ')
                elif t <= cur:
                    if t in idle_heads:
                        body_lines.append(ind + f"_r = idle({hx(t)})")
                        body_lines.append(ind + f"if _r != {hx(t)}:")
                        body_lines.append(ind + f"    if _r in {Lname}: b = _r; continue")
                        body_lines.append(ind + f"    return JUMP | _r")
                    else:
                        body_lines.append(ind + "_T[0] += 1")
                        body_lines.append(ind + f"if _T[0] > LIMIT:")
                        body_lines.append(ind + f"    _r = watchdog({hx(t)})")
                        body_lines.append(ind + f"    if _r != {hx(t)}:")
                        body_lines.append(ind + f"        if _r in {Lname}: b = _r; continue")
                        body_lines.append(ind + f"        return JUMP | _r")
                body_lines.append(ind + f"b = {hx(t)}; continue")
                return
            if len(ind) > 120:
                raise Relabel(t)
            emit_chain(t, ind, chain)

        # ---- структурный код ----
        def sgoto(t, cur, ind, S, acc):
            """Переход на t в структурном коде; True — код выпал к S.stop."""
            if len(ind) > MAX_INDENT:
                raise Unstructured(4)
            if t not in body:
                tail(t, cur, ind)
                return False
            F = st.flow
            L = S.loop
            if L is not None:
                if t == L.header:
                    if t in idle_heads:
                        wait('idle', t, ind)
                    else:
                        body_lines.append(ind + "_T[0] += 1")
                        body_lines.append(ind + "if _T[0] > LIMIT:")
                        wait('watchdog', t, ind + '    ')
                    body_lines.append(ind + "continue")
                    return False
                if t == L.follow:
                    body_lines.append(ind + "break")
                    return False
            if t == S.stop:
                return True
            if t in F.dup:
                return emit_chain(t, ind, frozenset(), S)
            if acc is not None and not F.fwd[t] <= acc:
                raise Unstructured(5)
            if t in F.loops:
                if S.depth >= MAX_LOOPS:
                    raise Unstructured(6)
                Lp = F.loops[t]
                before = set(st.emitted)
                body_lines.append(ind + "while True:")
                em.known = {}
                if emit_chain(t, ind + '    ', frozenset(), Ctx(Lp, None, S.depth + 1)):
                    raise Unstructured(7)
                if Lp.follow is None:
                    return False
                em.known = {}
                return sgoto(Lp.follow, t, ind, S, st.emitted - before)
            return emit_chain(t, ind, frozenset(), S)

        def sbranch(cond, T, Fa, k, ind, S):
            F = st.flow
            L = S.loop
            ms = [J for J in F.merges.get(k, ()) if L is None or J in L.body]
            if len(ms) > 1:
                raise Unstructured(8)
            sub = Ctx(L, ms[0], S.depth) if ms else S

            def trivial(t):
                return t in body and t == sub.stop and not (L is not None and t in (L.header, L.follow))
            if T == Fa:
                body_lines.append(ind + f"if {cond}: pass")
                falls = sgoto(T, k, ind, sub, {k})
            else:
                if trivial(T):
                    cond = f"not ({cond})"; T, Fa = Fa, T
                body_lines.append(ind + f"if {cond}:")
                n0 = len(body_lines)
                known = dict(em.known)
                fa = sgoto(T, k, ind + '    ', sub, {k})
                em.known = known
                if len(body_lines) == n0:
                    body_lines.append(ind + '    pass')
                if trivial(Fa):
                    falls = True
                elif fa:
                    body_lines.append(ind + "else:")
                    n0 = len(body_lines)
                    sgoto(Fa, k, ind + '    ', sub, {k})
                    if len(body_lines) == n0:
                        body_lines.append(ind + '    pass')
                    falls = True
                else:
                    falls = sgoto(Fa, k, ind, sub, {k})
            if ms:
                if not falls:
                    raise Unstructured(9)
                em.known = {}
                return sgoto(ms[0], k, ind, S, None)
            return falls

        # ---- общее для обоих режимов ----
        def joinable(a2, pred, S):
            """Можно ли продолжить код с a2 прямо здесь, без перехода."""
            if S is None:
                return a2 not in labelled
            F = st.flow
            if a2 in F.loops or a2 == S.stop:
                return False
            if S.loop is not None and a2 == S.loop.follow:
                return False
            return a2 in F.dup or F.fwd[a2] == {pred}

        def jump(t, cur, ind, chain, S):
            if S is None:
                goto(t, cur, ind, chain)
                return False
            return sgoto(t, cur, ind, S, {cur})

        def branch(cond, T, Fa, k, ind, chain, S):
            if S is None:
                body_lines.append(ind + f"if {cond}:")
                known = dict(em.known)
                goto(T, k, ind + '    ', chain)
                em.known = known
                goto(Fa, k, ind, chain)
                return False
            return sbranch(cond, T, Fa, k, ind, S)

        def mark(a, S):
            if S is not None:
                if a in st.emitted and a not in st.flow.dup:
                    raise Unstructured(10)
                st.emitted.add(a)

        def resume(ind, S):
            """Возврат в метку этой же функции (только у диспетчера)."""
            return [] if S is not None else [ind + f"    if _r in {Lname}: b = _r; continue"]

        def emit_chain(a, ind, chain, S=None):
            if S is None:
                if a in chain:
                    raise RuntimeError(f"цикл без метки {a:06X}")
                chain = chain | {a}
            while True:
                mark(a, S)
                i = ins[a]; op = i.op
                nxt = ins.get(i.next)
                fuse = False
                if (op in Emitter.FUSABLE and nxt is not None and nxt.op in ('bcc', 'scc') and i.next in body
                        and joinable(i.next, a, S) and not (op == 'move' and i.dst.mode == 'an')):
                    pu, pd = prog.flag_du[a]
                    lo_k = prog.live_out[i.next]
                    if not (lo_k & (pd | pu)) and (CC_USE[nxt.cond] & ~pd) == 0:
                        sz = i.size if op not in ('cmpa',) else 4
                        if op in ('moveq', 'btst', 'bchg', 'bclr', 'bset', 'swap'):
                            sz = 4
                        if Emitter.fused_cond(i, nxt.cond, sz) is not None and not (op in ('sub', 'subi', 'subq') and i.dst.mode == 'an'):
                            fuse = True
                out = []
                em.fused_size = None
                em.fused_ops = None
                if freg and not fuse and dead_store(i):
                    stats['мёртвых записей убрано'] += 1
                elif op not in ('bra', 'bcc', 'dbcc', 'jmp', 'jsr', 'bsr', 'rts', 'rte', 'rtr', 'trap', 'stop',
                                'illegal', 'linea', 'linef', 'trapv'):
                    em.insn(i, out, fuse)
                for s in out:
                    body_lines.append(ind + s)
                if fuse:
                    k = nxt
                    mark(k.addr, S)
                    sz = i.size
                    if op in ('cmpa', 'moveq', 'swap', 'btst', 'bchg', 'bclr', 'bset'):
                        sz = 4
                    if em.fused_size:
                        sz = em.fused_size
                    ops = em.fused_ops
                    if ops and 'r' in ops and k.cond == 15 and not re.fullmatch(r"\(?[ad]\d( & 0x[0-9A-F]+)?\)?|M\[0x[0-9A-F]+\]", ops['r']):
                        body_lines.append(ind + f"_r = {ops['r']}"); ops = None    # входит в условие дважды
                    cond = Emitter.fused_cond(i, k.cond, sz, ops)
                    if k.op == 'scc':
                        sub = []
                        em.dst_write(k.dst, 1, f"(255 if {cond} else 0)", sub)
                        for s in sub:
                            body_lines.append(ind + s)
                        a2 = k.next
                        if a2 in body and joinable(a2, k.addr, S):
                            a = a2; continue
                        return jump(a2, k.addr, ind, chain, S)
                    return branch(cond, k.target & 0xFFFFFF, k.next, k.addr, ind, chain, S)
                # управление потоком
                if op == 'bra':
                    return jump(i.target & 0xFFFFFF, a, ind, chain, S)
                if op == 'bcc':
                    return branch(CC_EXPR[i.cond], i.target & 0xFFFFFF, i.next, a, ind, chain, S)
                if op == 'dbcc':
                    if i.cond == 0:             # DBT: никогда не уменьшает и не переходит
                        return jump(i.next, a, ind, chain, S)
                    r = i.dst.reg
                    dec = f"(d{r} := d{r} & 0xFFFF0000 | (d{r} - 1) & 0xFFFF) & 0xFFFF != 0xFFFF"
                    cond = dec if i.cond == 1 else f"not {CC_EXPR[i.cond]} and {dec}"
                    return branch(cond, i.target & 0xFFFFFF, i.next, a, ind, chain, S)
                if op == 'jmp':
                    t = static_target(i.src)
                    if t is not None:
                        return jump(t & 0xFFFFFF, a, ind, chain, S)
                    out = []
                    ta = em.addr(i.src, 4, out)
                    for s in out:
                        body_lines.append(ind + s)
                    if S is None:
                        body_lines.append(ind + f"_t = ({ta}) & 0xFFFFFF")
                        body_lines.append(ind + f"if _t in {Lname}: b = _t; continue")
                        body_lines.append(ind + "return JUMP | _t")
                    else:
                        body_lines.append(ind + f"return JUMP | ({ta}) & 0xFFFFFF")
                    return False
                if op in ('jsr', 'bsr'):
                    t = target_of(i)
                    out = []
                    n = i.next
                    if freg and not (t is not None and t in prog.reg_local):
                        # своя функция держит регистры у себя: отдать нужные, забрать изменённые
                        em.known = {}
                        out = []
                        if t is None:
                            ta = em.addr(i.src, 4, out)
                            out.append(f"_t = ({ta}) & 0xFFFFFF")
                        for s_ in out:
                            body_lines.append(ind + s_)
                        sync_call(a, t, n, ind)
                        if n in body and joinable(n, a, S):
                            a = n; continue
                        return jump(n, a, ind, chain, S)
                    if t is not None and t in prog.reg_local:
                        # регистры — параметры и результаты
                        em.known = {}
                        args = ', '.join(regs(prog.reg_in[t]))
                        outs = regs(prog.reg_out[t])
                        lhs = (', '.join(outs) + ' = ') if outs else ''
                        body_lines.append(ind + f"{lhs}f_{t:06X}({args})")
                        if n in body and joinable(n, a, S):
                            a = n; continue
                        return jump(n, a, ind, chain, S)
                    if t is not None and t in prog.clean:
                        # обычная подпрограмма: без адреса возврата в памяти
                        em.known = {}
                        if t not in prog.may_jump:
                            body_lines.append(ind + f"f_{t:06X}()")
                        else:
                            body_lines.append(ind + f"_s7 = a7; _r = f_{t:06X}()")
                            body_lines.append(ind + "if _r is not None and (_r := jumps(_r, _s7)) is not None: return _r")
                        if n in body and joinable(n, a, S):
                            a = n; continue
                        return jump(n, a, ind, chain, S)
                    if t is not None and t in regions:
                        call = f"f_{t:06X}()"
                    else:
                        if t is None:
                            ta = em.addr(i.src, 4, out)
                            out.append(f"_t = ({ta}) & 0xFFFFFF")
                        else:
                            out.append(f"_t = {t}")
                        call = "CALL(_t)"
                    for s in out:
                        body_lines.append(ind + s)
                    n = i.next
                    em.known = {}
                    if n in prog.yields and S is None:
                        # планировщик вызывает функцию задачи; та может вернуться прыжком
                        body_lines.append(ind + f"_s7 = a7; push4({hx(n)})")
                        body_lines.append(ind + "try:")
                        body_lines.append(ind + f"    _r = {call}")
                        # хвостовой переход задачи (settle) тоже может кончиться возвратом в планировщик
                        body_lines.append(ind + f"    if _r != {hx(n)}: _r = settle(_r, {hx(n)}, _s7, {Lname})")
                        body_lines.append(ind + "except Yield as _y:")
                        body_lines.append(ind + "    b = _y.args[0]; continue")
                    else:
                        body_lines.append(ind + f"_s7 = a7; push4({hx(n)}); _r = {call}")
                    if S is None:
                        body_lines.append(ind + f"if _r != {hx(n)}:")
                        body_lines.append(ind + f"    _r = settle(_r, {hx(n)}, _s7, {Lname})")
                        body_lines.append(ind + f"    if _r != {hx(n)}:")
                        body_lines.append(ind + f"        if _r in {Lname}: b = _r; continue")
                        body_lines.append(ind + "        return _r")
                    else:
                        body_lines.append(ind + f"if _r != {hx(n)} and (_r := settle(_r, {hx(n)}, _s7)) != {hx(n)}: return _r")
                    if n in body and joinable(n, a, S):
                        a = n; continue
                    return jump(n, a, ind, chain, S)
                if op == 'rts':
                    if freg:
                        outs = regs(prog.reg_out[p])
                        body_lines.append(ind + ("return " + ', '.join(outs) if outs else "return"))
                    else:
                        body_lines.append(ind + ("return" if fclean else "return pop4()"))
                    return False
                if op == 'rtr':
                    body_lines.append(ind + "X, N, Z, V, C = set_ccr(pop2()); return pop4()"); return False
                if op == 'rte':
                    body_lines.append(ind + "return rte()"); return False
                if op in ('trap', 'trapv', 'illegal', 'linea', 'linef'):
                    vec = {'trap': 32 + i.data, 'illegal': 4, 'linea': 10, 'linef': 11, 'trapv': 7}[op]
                    em.known = {}
                    ret = i.next if op in ('trap', 'trapv') else i.addr
                    if op == 'trapv':
                        body_lines.append(ind + "if V:")
                        body_lines.append(ind + f"    _r = exception({vec}, {hx(ret)})")
                    else:
                        body_lines.append(ind + f"_r = exception({vec}, {hx(ret)})")
                    body_lines.append(ind + f"if _r != {hx(ret)}:")
                    body_lines.extend(resume(ind, S))
                    body_lines.append(ind + ("    raise Redirect(_r)" if fclean else "    return _r"))
                    if op in ('trap', 'trapv') and i.next in body:
                        return jump(i.next, a, ind, chain, S)
                    body_lines.append(ind + f"return JUMP | {hx(ret)}")
                    return False
                if op == 'stop':
                    em.known = {}
                    body_lines.append(ind + f"X, N, Z, V, C = set_sr({i.data & 0xFFFF})")
                    wait('idle', i.next, ind)
                    return jump(i.next, a, ind, chain, S)
                # обычная инструкция: дальше по порядку
                a2 = i.next
                if a2 in body and joinable(a2, a, S):
                    a = a2; continue
                return jump(a2, a, ind, chain, S)

        # Диспетчер по меткам: дерево сравнений.
        def tree(labels, ind):
            if len(labels) <= 4:
                for k, l in enumerate(labels):
                    body_lines.append(ind + ("if" if k == 0 else "elif") + f" b == {hx(l)}:")
                    em.known = {}
                    emit_chain(l, ind + '    ', frozenset())
                body_lines.append(ind + "else: raise Miss(b)")
                return
            mid = len(labels) // 2
            body_lines.append(ind + f"if b < {labels[mid]}:")
            tree(labels[:mid], ind + '    ')
            body_lines.append(ind + "else:")
            tree(labels[mid:], ind + '    ')

        prm = ''.join(r + ', ' for r in regs(prog.reg_in[p])) if freg else ''
        structured = False
        catch = any(ins[a].op in ('jsr', 'bsr') and ins[a].next in prog.yields for a in body)
        if catch:
            labelled |= body & prog.yields
            stats['планировщик'] += 1
        elif (body & prog.labels) - {p}:
            stats['причина: метки'] += 1
        else:
            for extend in (False, True):
                try:
                    st.flow = Flow(p, body, ins, extend)
                    em.known = {}
                    if sgoto(p, None, '    ', Ctx(), None) or st.emitted != body:
                        raise Unstructured(11)
                    structured = True
                    break
                except Unstructured as e:
                    body_lines.clear(); st.emitted.clear()
                    if extend:
                        stats[f'причина {e.args[0] if e.args else 0}'] += 1
                        stats.setdefault('_list', []).append((e.args[0] if e.args else 0, p, len(body)))
        if structured:
            stats['структурных'] += 1
            loc = [p]
            if freg:
                lines.append(f"\n\ndef {name}({prm.rstrip(', ')}):\n")
            else:
                lines.append(f"\n\ndef {name}({prm}b={hx(p)}):\n")
        else:
            stats['с диспетчером'] += 1
            while True:
                loc = sorted(labelled)
                body_lines.clear()
                try:
                    body_lines.append("    while 1:")
                    if len(loc) == 1:
                        em.known = {}
                        emit_chain(p, '        ', frozenset())
                    else:
                        tree(loc, '        ')
                    break
                except Relabel as e:
                    labelled.add(e.args[0])
            lines.append(f"\n\n{Lname} = frozenset({loc})\n")
            lines.append(f"def {name}({prm}b={hx(p)}):\n")
        if freg:
            text = '\n'.join(body_lines)
            if any(x in text for x in ('a7', 'push', 'pop', 'settle', 'jumps', 'set_sr', 'CALL', 'idle', 'watchdog')):
                lines.append("    global a7\n")
            # флаги-результаты, которые на части путей никому не нужны: начальное значение
            spare = regs(prog.reg_out[p] & ~prog.reg_in[p] & ((1 << 20) - (1 << 15)))
            if spare:
                lines.append("    " + " = ".join(spare) + " = 0\n")
        else:
            lines.append("    global d0, d1, d2, d3, d4, d5, d6, d7, a0, a1, a2, a3, a4, a5, a6, a7, X, N, Z, V, C\n")
        lines.append('\n'.join(body_lines) + '\n')
        if freg:
            # вход по адресу (JSR (An), переход): регистры из общих переменных
            outs = regs(prog.reg_out[p])
            lhs = (', '.join(outs) + ' = ') if outs else ''
            lines.append(f"\n\ndef g_{p:06X}(b=None):\n    global {', '.join(REGN)}\n"
                         f"    {lhs}{name}({', '.join(regs(prog.reg_in[p]))})\n")
        for l in loc:
            entry_table.append((l, name))
    for m in sorted(used_masks):
        names = regs(m)
        lines.append(f"\n\ndef _st_{m:04X}({', '.join('v' + x for x in names)}):\n    global {', '.join(names)}\n"
                     + ''.join(f"    {x} = v{x}\n" for x in names))
        lines.append(f"\n\ndef _ld_{m:04X}():\n    return {', '.join(names)}\n")
    lines.append("\nENTRY.update({\n")
    for l, name in entry_table:
        if l in prog.reg_local:
            lines.append(f"    {hx(l)}: (clean_entry(g_{l:06X}), {hx(l)}),\n")
        elif l in prog.clean:
            lines.append(f"    {hx(l)}: (clean_entry({name}), {hx(l)}),\n")
        else:
            lines.append(f"    {hx(l)}: ({name}, {hx(l)}),\n")
    lines.append("})\n")
    # Сигнатуры функций с регистрами в параметрах: (входы, выходы)
    lines.append("REGSIG = {\n")
    for q in sorted(prog.reg_local):
        lines.append(f"    {hx(q)}: ({tuple(regs(prog.reg_in[q]))!r}, {tuple(regs(prog.reg_out[q]))!r}),\n")
    lines.append("}\n")
    lines.append("CLEANF.update({\n")
    for l, name in entry_table:
        if l in prog.reg_local:
            lines.append(f"    {hx(l)}: g_{l:06X},\n")
        elif l in prog.clean:
            lines.append(f"    {hx(l)}: {name},\n")
    lines.append("})\n")
    out_path.write_text(''.join(lines), encoding='utf-8')
    lst = stats.pop('_list', [])
    print(', '.join(f"{k}: {v}" for k, v in stats.items()))
    (out_path.parent / 'unstructured.txt').write_text(''.join(f"{r} {a:06X} {n}\n" for r, a, n in sorted(lst)))
    return len(regions), len(entry_table)


PRELUDE = '''"""Сгенерировано tools/lift68k_py.py из кода 68000 Metal Slug (игра и BIOS). Не править."""
from mslug.hardware import M, rb, rw, rl, wb, ww, wl, HW

d0 = d1 = d2 = d3 = d4 = d5 = d6 = d7 = 0
a0 = a1 = a2 = a3 = a4 = a5 = a6 = a7 = 0
X = N = Z = V = C = 0
S = 1; IPL = 7; OSP = 0
JUMP = 0x80000000
LIMIT = 400000
_T = [0]
ENTRY = {}


class Miss(Exception):
    pass


class Yield(Exception):
    """Функция задачи досрочно вернулась в планировщик (прыжок на адрес)."""


class Unwound(Exception):
    """Раскрутка стека прошла через функцию с локальными регистрами."""


class Redirect(Exception):
    """Прерывание кадра увело исполнение в другое место (в игре не бывает)."""


CLEANF = {}     # обычные подпрограммы: вызываются без адреса возврата в памяти


def jumps(r, sp):
    """Обычная подпрограмма вернула хвостовой переход: выполнить его здесь же."""
    while r is not None and r & JUMP and a7 <= sp:
        f = CLEANF.get(r & 0xFFFFFF)
        if f is None:
            return r
        r = f()
    return r


def clean_entry(f):
    """Вход обычной подпрограммы для вызова через адрес (JSR (An), переход):
    вызывавший положил адрес возврата — снять его, как сделал бы RTS."""
    def g(b=None):
        sp0 = a7
        r = f()
        if r is not None:
            r = jumps(r, sp0)
            if r is not None:
                return r
        return pop4()
    return g


def getsr(x, n, z, v, c):
    return S << 13 | IPL << 8 | x << 4 | n << 3 | z << 2 | v << 1 | c


def gsr():
    return getsr(X, N, Z, V, C)


def set_ccr(v):
    """Флаги X N Z V C из байта CCR."""
    return v >> 4 & 1, v >> 3 & 1, v >> 2 & 1, v >> 1 & 1, v & 1


def set_sr(v):
    """Режим и уровень прерываний — в общие; флаги — результатом."""
    global S, IPL, a7, OSP
    s = v >> 13 & 1
    if s != S:
        a7, OSP = OSP, a7
        S = s
    IPL = v >> 8 & 7
    return set_ccr(v)


def set_sr_g(v):
    global X, N, Z, V, C
    X, N, Z, V, C = set_sr(v)


def get_usp():
    return OSP if S else a7


def set_usp(v):
    global OSP, a7
    if S: OSP = v
    else: a7 = v


def push4(v):
    global a7
    a7 = (a7 - 4) & 0xFFFFFFFF
    wl(a7, v)


def push2(v):
    global a7
    a7 = (a7 - 2) & 0xFFFFFFFF
    ww(a7, v)


def pop4():
    global a7
    v = rl(a7); a7 = (a7 + 4) & 0xFFFFFFFF
    return v & 0xFFFFFF


def pop2():
    global a7
    v = rw(a7); a7 = (a7 + 2) & 0xFFFFFFFF
    return v


def rte():
    sr = pop2(); pc = pop4(); set_sr_g(sr)
    return pc


def CALL(t):
    e = ENTRY.get(t)
    if e is None:
        raise Miss(t)
    return e[0](e[1])


def settle(r, n, sp, loc=()):
    """Вызов вернул не туда, куда ждали. Состояние целиком в переменных, поэтому
    продолжить с адреса можно в любом кадре Python: свой адрес — здесь, чужой
    переход — на месте, возврат выше по стеку — раскруткой к тому, кто его ждёт."""
    while True:
        if r & JUMP:
            if a7 > sp:
                return r        # стек снят выше этого кадра: переход сделает тот, чей он
            t = r & 0xFFFFFF
            if t == n or t in loc:
                return t
            r = CALL(t); continue
        if r == n:
            return r
        if a7 <= sp:
            # тот же уровень стека или глубже (PEA адрес / RTS): переход на месте
            if r in loc:
                return r
            r = CALL(r); continue
        return r


def exception(vec, ret):
    old = gsr()
    set_sr_g((old | 0x2000) & ~0x8000)
    sp = a7
    push4(ret); push2(old)
    r = CALL(rl(vec * 4) & 0xFFFFFF)
    return settle(r, ret, sp)


def irq(level, pc):
    old = gsr()
    set_sr_g(((old | 0x2000) & ~0x8700) | level << 8)
    sp = a7
    push4(pc); push2(old)
    r = CALL(rl(0x60 + level * 4) & 0xFFFFFF)
    if r != pc:
        r = settle(r, pc, sp)
    return r


def idle(pc):
    """Цикл ожидания кадра: кадр кончился — VBlank и его прерывание."""
    _T[0] = 0
    HW.vblank()
    if IPL < 1:
        return irq(1, pc) & 0xFFFFFF
    return pc


def asr32(d, k):
    """Арифметический сдвиг вправо 32-битного числа."""
    return ((d ^ 0x80000000) - 0x80000000 >> k) & 0xFFFFFFFF


def watchdog(pc):
    HW.watchdog(pc)
    return idle(pc)


def addx(s, d, bits, x, z):
    full = d + s + x
    m = (1 << bits) - 1
    r = full & m
    x = full >> bits & 1
    v = ((s ^ r) & (d ^ r)) >> (bits - 1) & 1
    return r, x, r >> (bits - 1), (z if r == 0 else 0), v, x


def subx(s, d, bits, x, z):
    m = (1 << bits) - 1
    r = (d - s - x) & m
    x = 1 if s + x > d else 0
    v = ((s ^ d) & (r ^ d)) >> (bits - 1) & 1
    return r, x, r >> (bits - 1), (z if r == 0 else 0), v, x


# Сдвиги: результат и флаги (X N Z V C); X на входе — для сдвига на 0.
def sh_lsl(d, n, bits, x=0):
    m = (1 << bits) - 1
    if n == 0: c = 0; r = d
    elif n <= bits: w = d << n; r = w & m; x = c = w >> bits & 1
    else: r = 0; x = c = 0
    return r, x, r >> (bits - 1) & 1, r == 0, 0, c


def sh_lsr(d, n, bits, x=0):
    if n == 0: c = 0; r = d
    elif n <= bits: r = d >> n; x = c = d >> (n - 1) & 1
    else: r = 0; x = c = 0
    return r, x, r >> (bits - 1) & 1, r == 0, 0, c


def sh_asr(d, n, bits, x=0):
    m = (1 << bits) - 1
    sd = d - (1 << bits) if d >> (bits - 1) else d
    if n == 0: c = 0; r = d
    elif n < bits: r = (sd >> n) & m; x = c = sd >> (n - 1) & 1
    else: r = m if sd < 0 else 0; x = c = 1 if sd < 0 else 0
    return r, x, r >> (bits - 1) & 1, r == 0, 0, c


def sh_asl(d, n, bits, x=0):
    m = (1 << bits) - 1
    if n == 0: c = 0; v = 0; r = d
    elif n < bits:
        w = d << n; r = w & m; x = c = w >> bits & 1
        mk = m & ~((1 << (bits - n - 1)) - 1)
        top = d & mk; v = 1 if (top != 0 and top != mk) else 0
    else:
        r = 0; x = c = (d & 1) if n == bits else 0; v = 1 if d != 0 else 0
    return r, x, r >> (bits - 1) & 1, r == 0, v, c


def sh_rol(d, n, bits):
    m = (1 << bits) - 1; r = d
    if n:
        k = n % bits
        if k: r = (d << k | d >> (bits - k)) & m
        c = r & 1
    else: c = 0
    return r, r >> (bits - 1) & 1, r == 0, 0, c


def sh_ror(d, n, bits):
    m = (1 << bits) - 1; r = d
    if n:
        k = n % bits
        if k: r = (d >> k | d << (bits - k)) & m
        c = r >> (bits - 1) & 1
    else: c = 0
    return r, r >> (bits - 1) & 1, r == 0, 0, c


def sh_roxl(d, n, bits, x=0):
    r = d
    if n:
        k = n % (bits + 1)
        if k:
            w = x << bits | d
            w = (w << k | w >> (bits + 1 - k)) & ((1 << (bits + 1)) - 1)
            r = w & ((1 << bits) - 1); x = w >> bits & 1
    return r, x, r >> (bits - 1) & 1, r == 0, 0, x


def sh_roxr(d, n, bits, x=0):
    r = d
    if n:
        k = n % (bits + 1)
        if k:
            w = x << bits | d
            w = (w >> k | w << (bits + 1 - k)) & ((1 << (bits + 1)) - 1)
            r = w & ((1 << bits) - 1); x = w >> bits & 1
    return r, x, r >> (bits - 1) & 1, r == 0, 0, x


def divu(s, d, n, z, c):
    """Результат и флаги N Z V C (при переполнении N Z C не меняются)."""
    if s == 0:
        raise ZeroDivisionError("DIVU на ноль")
    q, rem = divmod(d, s)
    if q < 0x10000:
        return q | rem << 16, q >> 15 & 1, q == 0, 0, 0
    return d, n, z, 1, c


def divs(s16, d, n, z, c):
    s = (s16 ^ 0x8000) - 0x8000
    if s == 0:
        raise ZeroDivisionError("DIVS на ноль")
    if d == 0x80000000 and s == -1:
        return 0, 0, 1, 0, 0
    sd = (d ^ 0x80000000) - 0x80000000
    q = abs(sd) // abs(s)
    if (sd < 0) != (s < 0): q = -q
    rem = sd - q * s
    if -0x8000 <= q < 0x8000:
        return (q & 0xFFFF) | (rem & 0xFFFF) << 16, q >> 15 & 1, q == 0, 0, 0
    return d, n, z, 1, c


def chk(bound16, v16, nxt):
    global N, Z, V, C
    v = (v16 ^ 0x8000) - 0x8000; bound = (bound16 ^ 0x8000) - 0x8000
    Z = 1 if v16 == 0 else 0; V = 0; C = 0
    if 0 <= v <= bound:
        return
    N = 1 if v < 0 else 0
    raise RuntimeError(f"CHK в {nxt:06X}")


def abcd(s, d, x, z):
    res = (s & 0x0F) + (d & 0x0F) + x
    v = ~res
    if res > 9: res += 6
    res += (s & 0xF0) + (d & 0xF0)
    c = 1 if res > 0x99 else 0
    if c: res -= 0xA0
    v = (v & res) >> 7 & 1
    n = res >> 7 & 1
    res &= 0xFF
    return res, c, n, (z if res == 0 else 0), v, c


def sbcd(s, d, x, z):
    res = (d & 0x0F) - (s & 0x0F) - x
    v = ~res
    if (res & 0xFFFFFFFF) > 9: res -= 6
    res += (d & 0xF0) - (s & 0xF0)
    c = 1 if (res & 0xFFFFFFFF) > 0x99 else 0
    if c: res += 0xA0
    res &= 0xFF
    v = (v & res) >> 7 & 1
    n = res >> 7 & 1
    return res, c, n, (z if res == 0 else 0), v, c


def nbcd(d, x, z):
    res = (0x9A - d - x) & 0xFF
    if res != 0x9A:
        v = ~res
        if (res & 0x0F) == 0x0A: res = (res & 0xF0) + 0x10
        res &= 0xFF
        v = (v & res) >> 7 & 1
        return res, 1, res >> 7 & 1, (z if res == 0 else 0), v, 1
    return None, 0, res >> 7 & 1, z, 0, 0


def reset():
    global a7, S, IPL
    S = 1; IPL = 7
    a7 = rl(0)
    return rl(4) & 0xFFFFFF


def run_from(pc):
    """Исполнять с адреса pc (переходы, ушедшие за верх стека, — на месте)."""
    while True:
        r = CALL(pc)
        pc = r & 0xFFFFFF


def run():
    pc = reset()
    while True:
        r = CALL(pc)
        pc = r & 0xFFFFFF
        continue
        raise RuntimeError(f"код вышел за верх стека: {r:06X}")
'''


def jump_tables(insns, prom, bios):
    """Входы таблиц переходов: JSR/JMP d(PC,Xn) в цепочку BRA/JMP и
    MOVE.W d(PC,Xn),Dn + JMP d(PC,Dn) — таблицы 16-битных смещений."""
    def word(a):
        src, o = (bios, a & 0x1FFFF) if a >= 0xC00000 else (prom, a)
        return int.from_bytes(src[o:o + 2], 'big') if o + 2 <= len(src) else None
    out = set()
    for i in insns.values():
        if i.op in ('jsr', 'jmp') and i.src.mode == 'pcidx':
            b = i.src.value & 0xFFFFFF
            out.add(b)
            a = b
            while a in insns and insns[a].op in ('bra', 'jmp') and len(out) < 10 ** 6:
                out.add(a); a = insns[a].next
            # таблица смещений, прочитанная перед переходом из той же базы
            for back in (2, 4, 6):
                j = insns.get(i.addr - back)
                if j is None or j.op not in ('move', 'movea') or j.src.mode != 'pcidx':
                    continue
                t = j.src.value & 0xFFFFFF
                for k in range(256):
                    w = word(t + 2 * k)
                    if w is None:
                        break
                    tgt = (b + ((w ^ 0x8000) - 0x8000)) & 0xFFFFFF
                    if tgt not in insns:
                        break
                    out.add(tgt)
                break
    return out


_bios_reach = None


def reachable_bios(insns, roots, addr):
    """Код BIOS, достижимый из roots по переходам и вызовам."""
    global _bios_reach
    if _bios_reach is None:
        seen = set(); work = list(roots)
        while work:
            x = work.pop()
            if x in seen or x not in insns:
                continue
            seen.add(x)
            i = insns[x]
            work.extend(succs_of(i))
            if i.op in ('jsr', 'bsr'):
                t = target_of(i)
                if t is not None:
                    work.append(t)
                work.append(i.next)
        _bios_reach = seen
    return addr in _bios_reach


def detect_idle(prog):
    """Циклы опроса: тело короткое, читает только постоянные адреса ОЗУ или
    портов, пишет только в регистры, порты или счётчик (ADDQ/SUBQ по адресу),
    не вызывает функций. Такой цикл ждёт события извне — кадра, ответа звука,
    часов; в нём кончается кадр."""
    ins = prog.ins; found = set()
    code = set()
    for body, _ in prog.regions.values():
        code |= body
    for b in code:
        i = ins[b]
        if i.op not in ('bcc', 'bra', 'dbcc'):
            continue
        h = i.target & 0xFFFFFF
        if h > b or b - h > 40:
            continue
        ok = True; reads = False; a = h; n = 0
        while a <= b and ok:
            j = ins.get(a)
            if j is None:
                ok = False; break
            n += 1
            for e, is_dst in ((j.src, False), (j.dst, True)):
                if e.mode in ('ind', 'postinc', 'predec', 'd16', 'idx', 'pcidx'):
                    ok = False
                if e.mode == 'abs':
                    v = e.value & 0xFFFFFF
                    writes = is_dst and j.op not in ('tst', 'cmpi', 'cmp', 'btst')
                    if writes:
                        if not (0x300000 <= v < 0x400000 or j.op in ('addq', 'subq')):
                            ok = False
                    else:
                        if 0x100000 <= v < 0x400000:
                            reads = True
            if j.op in ('jsr', 'bsr', 'jmp', 'rts', 'movem_to_mem', 'movem_to_reg', 'trap'):
                ok = False
            if j.op in ('bra', 'bcc', 'dbcc') and a != b:
                t = j.target & 0xFFFFFF
                if not (h <= t <= b or t > b):
                    ok = False
            a = j.next
        if ok and reads and n <= 12:
            found.add(h)
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--ir', type=Path, default=ROOT / 'build/native/generated/recomp_ir.txt')
    ap.add_argument('--out', type=Path, default=ROOT / 'build/lift/mslug_code.py')
    ap.add_argument('--entries', type=Path, default=ROOT / 'build/lift/entries.txt')
    ap.add_argument('--idle', type=Path, default=ROOT / 'tools/lift_idle.txt')
    ap.add_argument('--cand-ir', type=Path, help='разбор m68krecomp с кандидатами в код сценариев входами')
    ap.add_argument('--no-bios', action='store_true', help='без аркадного BIOS (игра запускается через python/mslug/system.py)')
    a = ap.parse_args()
    import sys
    sys.setrecursionlimit(20000)
    insns = load(a.ir)
    extra = set()
    for path in (ROOT / 'build/entries.txt', a.entries):
        if path.exists():
            extra |= {int(l, 16) for l in path.read_text().split() if l.strip()}
    raw = (ROOT / 'build/roms/201-p1.p1').read_bytes()
    sw = lambda b: bytes(b[k ^ 1] for k in range(len(b)))
    prom = sw(raw[0x100000:]) + sw(raw[:0x100000])
    bios = sw((ROOT / 'build/roms/sp-s2.sp1').read_bytes())
    # Векторы, точки входа игры для BIOS, таблица вызовов BIOS.
    for v in range(64):
        for src in (prom, bios):
            t = int.from_bytes(src[v * 4:v * 4 + 4], 'big') & 0xFFFFFF
            if t in insns:
                extra.add(t)
    for e in (0x122, 0x128, 0x12E, 0x134):
        extra.add(e)
    for e in range(0xC00402, 0xC00500, 6):
        extra.add(e)
    idle = set()
    if a.idle.exists():
        idle = {int(l.split('#')[0], 16) for l in a.idle.read_text().splitlines() if l.split('#')[0].strip()}
    pointers = set()
    for src, base in ((prom, 0), (bios, 0xC00000)):
        for o in range(0, len(src) - 3, 2):
            v = int.from_bytes(src[o:o + 4], 'big')
            if v in insns:
                pointers.add(v)
    for i in insns.values():
        for e in (i.src,):
            if i.op in ('lea', 'pea') and e.mode in ('abs', 'pcd16'):
                pointers.add(e.value & 0xFFFFFF)
            if i.op in ('move', 'movea') and e.mode == 'imm' and i.size == 4:
                pointers.add(e.value & 0xFFFFFF)
    pointers |= jump_tables(insns, prom, bios)
    # Таблица BRA/JMP, на которую указывает адрес (LEA таблица,A0 / JMP (A0,Dn)): входы все.
    for p0 in list(pointers):
        q = p0
        while q in insns and insns[q].op in ('bra', 'jmp'):
            pointers.add(q); q = insns[q].next
    if a.no_bios:
        # Без аркадного BIOS: из его кода нужны только вывод текста и очистка
        # fix-слоя; системные вызовы (кнопки, старт, карта) — python/mslug/system.py.
        keep = {0xC004C2, 0xC004CE}
        insns = {k: v for k, v in insns.items() if k < 0xC00000 or reachable_bios(insns, keep, k)}
        extra = {e for e in extra if e < 0xC00000 or e in keep}
        pointers = {p0 for p0 in pointers if p0 < 0xC00000}
    prog = Program(insns, extra, pointers)
    # Код внутри сценариев событий: после команды 0006 интерпретатор $043834
    # делает JSR 2(A1) — в сам сценарий. Ссылок на такой код нет; берём куски,
    # которые доходят до RTS и не лежат внутри уже найденных функций.
    covered = set()
    for body, _ in prog.regions.values():
        covered |= body
    # Второй вид: блоки сценария `dc.w n` или `dc.l x, dc.w n`, за ними код; на
    # блок указывает адрес в ПЗУ (код блока сам пишет `move.l #следующий,(a0)`).
    # Кандидаты пишутся в script_candidates.txt — их надо дать m68krecomp
    # входами (--entries), чтобы он разобрал код с этого адреса.
    def word(q):
        return int.from_bytes(prom[q:q + 2], 'big')
    # Длина заголовка разная, поэтому кандидат — любой чётный адрес до 40 байт
    # после начала блока; настоящий код блока кончается `move.l #следующий,(An); rts`.
    heads = set()
    for x in range(0, 0x100000 - 6, 2):
        P = int.from_bytes(prom[x:x + 4], 'big')
        if word(x - 2) & 0xF1FF == 0x20BC or (0x80 <= P < 0xFFFC0 and P % 2 == 0 and word(P) < 0x10):
            if 0x80 <= P < 0xFFFC0 and P % 2 == 0:
                heads.add(P)
    blocks = {P + k for P in heads for k in range(2, 42, 2)} - covered
    a.out.parent.mkdir(parents=True, exist_ok=True)
    (a.out.parent / 'script_candidates.txt').write_text(''.join(f"{q:06X}\n" for q in sorted(blocks)))
    scripts = set()
    # Проверка кандидатов — по отдельному разбору m68krecomp, которому дали их
    # входами (--cand-ir); в основной разбор попадают только принятые.
    cins = load(a.cand_ir) if a.cand_ir and a.cand_ir.exists() else insns
    for q, i in cins.items():
        if not 4 <= q < 0x100000 or q in covered:
            continue
        cmd6 = int.from_bytes(prom[q - 2:q], 'big') == 6
        if not cmd6 and q not in blocks:
            continue
        x = q; n = 0; prev = None
        while n < 40 and x in cins:
            j = cins[x]; n += 1
            if j.op == 'rts':
                if cmd6 or (prev is not None and prev.op == 'move' and prev.size == 4
                            and prev.src.mode == 'imm' and prev.dst.mode == 'ind'):
                    scripts.add(q)
                break
            prev = j
            if j.op in ('illegal', 'linea', 'linef', 'rte', 'trap', 'stop', 'reset'):
                break
            x = j.next
    if scripts:
        print(f"код в сценариях: {len(scripts)} кусков")
        a.out.parent.mkdir(parents=True, exist_ok=True)
        (a.out.parent / 'script_entries.txt').write_text(''.join(f"{q:06X}\n" for q in sorted(scripts)))
        prog = Program(insns, extra | scripts, pointers)
    # Возвраты задач в планировщик: туда только прыгают (теперь — Yield), это
    # не начала функций; планировщик остаётся одной функцией.
    ys = prog.find_yields()
    print(f"возвраты задач в планировщик: {' '.join(f'{y:06X}' for y in sorted(ys))}")
    if ys:
        prog = Program(insns, (extra | scripts) - ys, pointers - ys, stops=ys)
    prog.liveness()
    clean = prog.classify_stack()
    print(f"обычные подпрограммы (без адреса возврата в памяти): {len(clean)} из {len(prog.regions)}")
    unwind=set()
    for unw in (ROOT/'tools/lift_unwind.txt',ROOT/'build/lift/unwind.txt'):
        if unw.exists():unwind.update(int(x,16) for x in unw.read_text().split())
    rl = prog.reg_analysis(unwind)
    print(f"регистры в параметрах и локальных переменных: {len(rl)} функций")
    auto = detect_idle(prog)
    (a.out.parent / 'idle_auto.txt').write_text(''.join(f"{h:06X}\n" for h in sorted(auto)))
    print(f"циклы ожидания: {len(auto)} найдено, {len(idle)} отмечено вручную")
    idle |= auto
    a.out.parent.mkdir(parents=True, exist_ok=True)
    nf, ne = generate(prog, a.out, prom, bios, idle)
    print(f"{a.out}: {nf} функций, {ne} входов, {sum(len(b) for b, _ in prog.regions.values())} инструкций")


if __name__ == '__main__':
    main()
