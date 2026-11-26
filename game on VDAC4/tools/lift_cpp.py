"""Код игры на Python (build/lift/mslug_code.py) -> C++ для VDAC4 (ESP32-S3) и ПК.

mslug_code.py — узкое подмножество Python, которое пишет tools/lift68k_py.py:
присваивания, if/while, вызовы, M[...]. Здесь он разбирается через ast и
записывается на C++ без изменения смысла, поэтому C++ сверяется с уже
проверенным Python кадр в кадр.

  * общее состояние (регистры, флаги, ОЗУ) — в структуре Regs, указатель на неё
    R — первый параметр всех функций: так модули кода VDAC4 видят одно и то же
    состояние, а обращение к регистру — короткая загрузка от базы;
  * функции с регистрами в параметрах (REGSIG) -> void f_X(Regs*, ...): входы —
    по значению, выходы — ссылками; результат — в переменных вызывающего;
  * остальные функции -> uint32_t f_X(Regs*, uint32_t b): регистры общие (R->d0 ...),
    возвращают адрес продолжения или NONE (Python None);
  * все числа — uint32_t (генератор пишет код, верный в 32 битах);
  * исключения Python -> ms_yield (longjmp в планировщик), ms_fatal;
  * таблица входов (ENTRY), обычные подпрограммы (CLEANF), наборы меток (L_) —
    отсортированные массивы.

Выход: build/cpp/ms_code.h, ms_code_NN.cpp, ms_tables.cpp.
"""
import argparse
import ast
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REGN = ['d0', 'd1', 'd2', 'd3', 'd4', 'd5', 'd6', 'd7', 'a0', 'a1', 'a2', 'a3', 'a4', 'a5', 'a6',
        'X', 'N', 'Z', 'V', 'C']
GLOBALS = set(REGN) | {'a7', 'S', 'IPL', 'OSP'}
# Помощники, возвращающие несколько значений: в C++ выходы — первыми, ссылками.
TUPLE_HELPERS = {'set_ccr', 'set_sr', 'addx', 'subx', 'divu', 'divs', 'abcd', 'sbcd', 'nbcd',
                 'sh_lsl', 'sh_lsr', 'sh_asr', 'sh_asl', 'sh_rol', 'sh_ror', 'sh_roxl', 'sh_roxr'}
# Помощники без общего состояния: им R не передаётся.
PURE = {'addx', 'subx', 'divu', 'divs', 'abcd', 'sbcd', 'nbcd', 'set_ccr', 'asr32',
        'sh_lsl', 'sh_lsr', 'sh_asr', 'sh_asl', 'sh_rol', 'sh_ror', 'sh_roxl', 'sh_roxr'}
# Функции игры, которые подменяет система (python/mslug/system.py -> cpp/ms_system.cpp):
# своё определение в C++ называется f_X_game.
HOOKS = {0x001C44, 0x052050, 0x099CEE, 0x099FD2, 0x099FF2}
FILES = 32
MODULES = 4                      # ELF-модули кода на VDAC4 (по FILES/MODULES файлов)
APP = -1


class Unsupported(Exception):
    pass


def lit(v):
    if isinstance(v, bool):
        return '1u' if v else '0u'
    if v < 0:
        raise Unsupported(f'отрицательная константа {v}')
    if v > 0xFFFFFFFF:
        raise Unsupported(f'константа шире 32 бит {v:#x}')
    return f'0x{v:X}u' if v > 9 else f'{v}u'


class Func:
    def __init__(self, node, sigs):
        self.node = node
        self.name = node.name
        self.addr = int(self.name[2:], 16) if self.name.startswith(('f_', 'g_')) else None
        self.kind = 'P'
        if self.name.startswith('f_') and self.addr in sigs:
            self.kind = 'C'
        elif self.name.startswith(('g_', '_st_')):
            self.kind = 'V'
        elif self.name.startswith('_ld_'):
            self.kind = 'L'
        self.sig = sigs.get(self.addr) if self.kind == 'C' else None
        self.globals = set()
        for n in ast.walk(node):
            if isinstance(n, ast.Global):
                self.globals |= set(n.names)
        self.params = [a.arg for a in node.args.args]
        self.defaults = {}
        d = node.args.defaults
        for a, v in zip(node.args.args[len(node.args.args) - len(d):], d):
            self.defaults[a.arg] = ast.literal_eval(v)

    def cname(self):
        if self.addr is not None and self.addr in HOOKS and self.name.startswith('f_'):
            return self.name + '_game'
        return self.name

    def cparams(self, with_defaults):
        """Параметры C++ (после Regs* R): для функций C — входы и выходы в порядке REGN."""
        ps = ['Regs* R']
        if self.kind == 'C':
            # регистры — через R: при входе берёт входы в свои переменные,
            # при выходе кладёт результаты обратно
            if 'b' in self.params:
                ps.append('uint32_t b' + (f' = {lit(self.defaults["b"])}' if with_defaults else ''))
        elif self.kind == 'L':
            for k, r in enumerate(self.ld_names()):
                ps.append(f'uint32_t& o{k}')
        else:
            for p in self.params:
                if p in self.defaults:
                    dflt = self.defaults[p]
                    ps.append(f'uint32_t {p}' + ((' = 0u' if dflt is None else f' = {lit(dflt)}') if with_defaults else ''))
                else:
                    ps.append(f'uint32_t {p}')
        return ', '.join(ps)

    def ld_names(self):
        v = self.node.body[-1].value
        return [e.id for e in v.elts] if isinstance(v, ast.Tuple) else [v.id]

    def ret_type(self):
        return 'uint32_t' if self.kind == 'P' else 'void'

    def proto(self, with_defaults=True, name=None):
        return f'{self.ret_type()} {name or self.cname()}({self.cparams(with_defaults)})'


class Emitter:
    def __init__(self, sigs):
        self.sigs = sigs
        self.f = None
        self.locs = set()
        self.out = []
        self.gotos = 0

    def nm(self, n):
        """Имя переменной в C++: своя (параметр, локальная) или общее состояние R->."""
        if n in self.locs:
            return n
        if n in GLOBALS:
            return f'R->{n}'
        return n

    def is_c(self, fn):
        return fn.startswith('f_') and int(fn[2:], 16) in self.sigs

    # ---- выражения ----
    def expr(self, e):
        if isinstance(e, ast.Constant):
            if e.value is None:
                return 'NONE'
            if isinstance(e.value, (bool, int)):
                return lit(e.value)
            raise Unsupported(f'константа {e.value!r}')
        if isinstance(e, ast.Name):
            if e.id in ('True', 'False'):
                return '1u' if e.id == 'True' else '0u'
            return self.nm(e.id)
        if isinstance(e, ast.BinOp):
            op = {ast.Add: '+', ast.Sub: '-', ast.Mult: '*', ast.BitAnd: '&', ast.BitOr: '|',
                  ast.BitXor: '^', ast.LShift: '<<', ast.RShift: '>>'}.get(type(e.op))
            if op is None:
                raise Unsupported(f'операция {type(e.op).__name__}')
            return f'({self.expr(e.left)} {op} {self.expr(e.right)})'
        if isinstance(e, ast.UnaryOp):
            v = self.expr(e.operand)
            if isinstance(e.op, ast.Not):
                return f'(!{v})'
            if isinstance(e.op, ast.USub):
                return f'(0u - {v})'
            if isinstance(e.op, ast.Invert):
                return f'(~{v})'
            raise Unsupported('унарная операция')
        if isinstance(e, ast.BoolOp):
            op = ' && ' if isinstance(e.op, ast.And) else ' || '
            return '(' + op.join(self.cond(v) for v in e.values) + ')'
        if isinstance(e, ast.Compare):
            parts = []
            left = e.left
            for op, right in zip(e.ops, e.comparators):
                if isinstance(op, (ast.In, ast.NotIn)):
                    s = f'{self.expr(right)}.has({self.expr(left)})'
                    parts.append(s if isinstance(op, ast.In) else f'!{s}')
                elif isinstance(op, (ast.Is, ast.IsNot)):
                    if not (isinstance(right, ast.Constant) and right.value is None):
                        raise Unsupported('is не с None')
                    parts.append(f'({self.expr(left)} {"==" if isinstance(op, ast.Is) else "!="} NONE)')
                else:
                    o = {ast.Eq: '==', ast.NotEq: '!=', ast.Lt: '<', ast.LtE: '<=', ast.Gt: '>', ast.GtE: '>='}[type(op)]
                    parts.append(f'({self.expr(left)} {o} {self.expr(right)})')
                left = right
            return parts[0] if len(parts) == 1 else '(' + ' && '.join(parts) + ')'
        if isinstance(e, ast.IfExp):
            return f'({self.cond(e.test)} ? {self.expr(e.body)} : {self.expr(e.orelse)})'
        if isinstance(e, ast.NamedExpr):
            return f'({self.nm(e.target.id)} = {self.expr(e.value)})'
        if isinstance(e, ast.Subscript):
            if isinstance(e.value, ast.Name) and e.value.id == '_T':
                return 'R->T0'
            if isinstance(e.value, ast.Name) and e.value.id == 'M':
                return f'R->M[{self.expr(e.slice)}]'
            if isinstance(e.value, ast.Attribute) and e.value.attr == 'args':
                return '_yv'
            raise Unsupported('индекс')
        if isinstance(e, ast.Call):
            fn = e.func.id if isinstance(e.func, ast.Name) else None
            if fn is None:
                raise Unsupported('вызов не по имени')
            if self.is_c(fn):
                raise Unsupported(f'функция C {fn} в выражении')
            if fn in TUPLE_HELPERS:
                raise Unsupported(f'{fn} в выражении')
            args = [self.expr(a) if not (fn == 'settle' and k == 3) else a.id for k, a in enumerate(e.args)]
            if fn in ('ww','wl') and self.graphics_writer and not (
                e.args and isinstance(e.args[0],ast.Constant) and
                (e.args[0].value&0xfe0000)!=0x3c0000):
                # Keep the native map/shape writer and its object context.
                # These were lost when CPU.pc/CPU.a[] disappeared with 68k.
                # Map routines address the plane descriptor through A0:
                # +22/+24 scroll, +28 first SCB column, +52 row offsets.
                # A6 is the common board context and merges unrelated planes.
                owner='a0' if 0x051000<=self.f.addr<0x052000 else 'a2'
                args += [lit(self.f.addr),self.nm(owner)]
                fn += '_graphics'
            if fn not in PURE:
                args = ['R'] + args
            return f'{fn}(' + ', '.join(args) + ')'
        raise Unsupported(f'выражение {type(e).__name__}')

    def is_bool(self, e):
        return isinstance(e, (ast.Compare, ast.BoolOp)) or (isinstance(e, ast.UnaryOp) and isinstance(e.op, ast.Not))

    def cond(self, e):
        s = self.expr(e)
        return s if self.is_bool(e) else f'({s} != 0)'

    # ---- операторы ----
    def emit(self, line, ind):
        self.out.append('    ' * ind + line)

    def call_stmt(self, call, targets, ind):
        """Вызов с несколькими результатами: функция C, чтение общих регистров, помощник."""
        fn = call.func.id
        if self.is_c(fn):
            ins, outs = self.sigs[int(fn[2:], 16)]
            if list(targets) != list(outs):
                raise Unsupported(f'вызов {fn}: результаты не по именам {targets} {outs}')
            if len(call.args) != len(ins) or any(not isinstance(a, ast.Name) or a.id != r for a, r in zip(call.args, ins)):
                raise Unsupported(f'вызов {fn}: входы не по именам регистров')
            for r in ins:                      # входы — в R (у вызывающего с общими они уже там)
                if r in self.locs:
                    self.emit(f'R->{r} = {r};', ind)
            self.emit(f'{fn}(R);', ind)
            for r in targets:                  # результаты — к себе
                if r in self.locs:
                    self.emit(f'{r} = R->{r};', ind)
            return
        if fn.startswith('_ld_'):                 # забрать общие регистры к себе
            for t in targets:
                self.emit(f'{self.nm(t)} = R->{t};', ind)
            return
        if fn in TUPLE_HELPERS:
            args = [self.nm(t) for t in targets] + [self.expr(a) for a in call.args]
            if fn not in PURE:
                args = ['R'] + args
            self.emit(f'{fn}({", ".join(args)});', ind)
            return
        raise Unsupported(f'кортеж из {fn}')

    def dispatch_labels(self, loop):
        """Метки блоков цикла-диспетчера `while 1: if b < X: … elif b == A: …`.

        Переход `b = A; continue` идёт по дереву сравнений b — по нескольку ветвлений
        в разных строках кэша на каждый переход. Если тело цикла — только это дерево,
        то после `b = A` поиск неизбежно приходит в лист `b == A`, и переход можно
        писать прямо: `goto`. Берутся только листья, до которых поиск по A доходит
        (границы `<` по пути сходятся, A в цепочке не повторяется)."""
        if len(loop.body) != 1 or not isinstance(loop.body[0], ast.If):
            return {}
        labels, seen = {}, set()

        def b_test(node):
            t = node.test
            if (isinstance(t, ast.Compare) and isinstance(t.left, ast.Name) and t.left.id == 'b'
                    and len(t.ops) == 1 and isinstance(t.comparators[0], ast.Constant)
                    and isinstance(t.comparators[0].value, int) and isinstance(t.ops[0], (ast.Eq, ast.Lt))):
                return type(t.ops[0]), t.comparators[0].value
            return None, None

        def walk(stmts, lo, hi):
            if len(stmts) != 1 or not isinstance(stmts[0], ast.If):
                return
            node = stmts[0]
            op, v = b_test(node)
            if op is ast.Lt:
                walk(node.body, lo, min(hi, v))
                walk(node.orelse, max(lo, v), hi)
            elif op is ast.Eq:
                if v in seen:
                    labels.pop(v, None)
                elif lo <= v < hi:
                    labels[v] = node
                seen.add(v)
                walk(node.orelse, lo, hi)
        walk(loop.body, 0, 1 << 32)
        self.nloop += 1
        out = {}
        for v, node in labels.items():
            name = f'L{self.nloop}_{v:X}'
            self.leaf_label[id(node)] = name
            out[v] = name
        return out

    def label(self, node, ind):
        name = self.leaf_label.get(id(node))
        if name:
            self.emit(f'{name}:;', ind)

    # ---- холодные ветки ----
    # Профиль веток снимается на ПК (--profile: счётчик в начале каждой ветки, ms_host со
    # сценарием игры). Ветка if, ни разу не исполненная в исполнявшейся функции, уходит в
    # конец функции: `if (c) goto MCn; …иначе… MRn:;`, а в конце `MCn: ветка; goto MRn;`.
    # Смысл кода от этого не меняется (устаревший профиль портит только раскладку), а горячий
    # путь функции становится плотнее: кэш команд ESP32-S3 — 16 КБ, и внутри самых горячих
    # функций четверть строк кэша занимал код, который за кадр не исполняется.
    def arm_key(self, node, arm):
        return f'{self.f.name} {self.if_ord[id(node)]} {arm}'

    def prof(self, key, ind):
        if self.profile is not None:
            self.emit(f'++ms_prof[{len(self.profile)}];', ind)
            self.profile.append(key)

    def cold_arm(self, node, arm, body):
        if self.cold is None or self.in_cold or self.in_lambda or self.f.name not in self.cold_funcs:
            return False
        if self.arm_key(node, arm) not in self.cold:
            return False
        weight = sum(isinstance(n, (ast.stmt, ast.Call)) for s in body for n in ast.walk(s))
        return weight >= 3 and self.movable(body)

    def movable(self, body):
        """Ветку можно вынести, если continue/break в ней не относятся к текущему циклу
        (кроме `b = A; continue`, который становится goto)."""
        loop = self.loops[-1] if self.loops else None
        for k, s in enumerate(body):
            if isinstance(s, ast.Break):
                return False
            if isinstance(s, ast.Continue):
                prev = body[k - 1] if k else None
                if not (isinstance(loop, dict) and isinstance(prev, ast.Assign) and len(prev.targets) == 1
                        and isinstance(prev.targets[0], ast.Name) and prev.targets[0].id == 'b'
                        and isinstance(prev.value, ast.Constant) and prev.value.value in loop):
                    return False
            if isinstance(s, ast.If) and not (self.movable(s.body) and self.movable(s.orelse)):
                return False
            if isinstance(s, ast.Try):
                return False
        return True

    def emit_cold(self):
        """Вынесенные ветки — в конце функции, каждая со своей меткой входа и возвратом за if."""
        k = 0
        while k < len(self.cold_out):
            n, node, body, loops, back = self.cold_out[k]
            saved, self.loops, self.in_cold = self.loops, loops, True
            self.emit(f'MC{n}:;', 1)
            if node is not None:
                self.label(node, 1)
            self.stmts(body, 1)
            self.emit(f'goto {back};', 1)
            self.loops, self.in_cold = saved, False
            k += 1

    def emit_if(self, s, ind):
        back = []                        # метка за всей цепочкой if/else if — туда возвращаются ветки

        def move(node, body):
            if not back:
                back.append(f'MR{self.nret}')
                self.nret += 1
            n = len(self.cold_out)
            self.cold_out.append((n, node, body, list(self.loops), back[0]))
            self.moved += 1
            self.emit(f'goto MC{n};', ind + 1)

        node, head = s, 'if'
        while True:
            self.emit(f'{head} ({self.cond(node.test)}) {{', ind)
            if self.cold_arm(node, 'T', node.body):
                move(node, node.body)
            else:
                self.label(node, ind + 1)
                self.prof(self.arm_key(node, 'T'), ind + 1)
                self.stmts(node.body, ind + 1)
            orelse = node.orelse
            if len(orelse) == 1 and isinstance(orelse[0], ast.If):
                node, head = orelse[0], '} else if'
                continue
            if orelse:
                self.emit('} else {', ind)
                if self.cold_arm(node, 'E', orelse):
                    move(None, orelse)
                else:
                    self.prof(self.arm_key(node, 'E'), ind + 1)
                    self.stmts(orelse, ind + 1)
            self.emit('}', ind)
            break
        if back:
            self.emit(f'{back[0]}:;', ind)

    def stmts(self, body, ind):
        k = 0
        while k < len(body):
            s = body[k]
            nxt = body[k + 1] if k + 1 < len(body) else None
            loop = self.loops[-1] if self.loops else None
            if (isinstance(nxt, ast.Continue) and isinstance(loop, dict) and isinstance(s, ast.Assign)
                    and len(s.targets) == 1 and isinstance(s.targets[0], ast.Name) and s.targets[0].id == 'b'
                    and isinstance(s.value, ast.Constant) and s.value.value in loop):
                self.emit(f'b = {lit(s.value.value)}; goto {loop[s.value.value]};', ind)
                self.gotos += 1
                k += 2
                continue
            self.stmt(s, ind)
            k += 1

    def stmt(self, s, ind):
        if isinstance(s, ast.Global):
            return
        if isinstance(s, ast.Pass):
            self.emit(';', ind)
            return
        if isinstance(s, ast.Assign):
            if len(s.targets) == 1 and isinstance(s.targets[0], ast.Tuple):
                tg = [t.id for t in s.targets[0].elts]
                if isinstance(s.value, ast.Call):
                    self.call_stmt(s.value, tg, ind)
                    return
                if isinstance(s.value, ast.Tuple):
                    vals = [self.expr(v) for v in s.value.elts]
                    tmp = [f'_t{k}' for k in range(len(vals))]
                    self.emit('{ ' + ' '.join(f'uint32_t {t} = {v};' for t, v in zip(tmp, vals)) + ' '
                              + ' '.join(f'{self.nm(n)} = {t};' for n, t in zip(tg, tmp)) + ' }', ind)
                    return
                raise Unsupported('кортеж')
            v = s.value
            if (isinstance(v, ast.Call) and isinstance(v.func, ast.Name) and len(s.targets) == 1
                    and isinstance(s.targets[0], ast.Name)
                    and (v.func.id in TUPLE_HELPERS or v.func.id.startswith('_ld_') or self.is_c(v.func.id))):
                self.call_stmt(v, [s.targets[0].id], ind)
                return
            val = self.expr(v)
            for t in s.targets:
                self.emit(f'{self.expr(t)} = {val};', ind)
                if self.f.addr==0x05b370 and self.f.kind=='C' and isinstance(t,ast.Name) and t.id=='a3' and 'd5' in ast.unparse(v):
                    # Both queue directions resolve a fresh twelve-byte shape
                    # chain here. A1/A2 individually cannot identify the entry.
                    self.emit('R->graphics_group = (a3 & 0xffffffu) | 0x80000000u;',ind)
                    self.group_hooks+=1
            return
        if isinstance(s, ast.AugAssign):
            op = {ast.Add: '+=', ast.Sub: '-=', ast.BitAnd: '&=', ast.BitOr: '|=', ast.BitXor: '^=',
                  ast.LShift: '<<=', ast.RShift: '>>='}[type(s.op)]
            self.emit(f'{self.expr(s.target)} {op} {self.expr(s.value)};', ind)
            return
        if isinstance(s, ast.Expr):
            v = s.value
            if isinstance(v, ast.Call) and isinstance(v.func, ast.Name) and self.is_c(v.func.id):
                self.call_stmt(v, [], ind)
                return
            if isinstance(v, ast.Call) and isinstance(v.func, ast.Name) and v.func.id.startswith('_st_'):
                for reg, arg in zip(self.st_regs[v.func.id], v.args):
                    self.emit(f'R->{reg} = {self.expr(arg)};', ind)
                return
            self.emit(f'{self.expr(v)};', ind)
            return
        if isinstance(s, ast.If):
            self.emit_if(s, ind)
            return
        if isinstance(s, ast.While):
            if not (isinstance(s.test, ast.Constant) and s.test.value):
                raise Unsupported('while не бесконечный')
            self.emit('for (;;) {', ind)
            self.loops.append(self.dispatch_labels(s))
            self.stmts(s.body, ind + 1)
            self.loops.pop()
            self.emit('}', ind)
            return
        if isinstance(s, ast.Continue):
            self.emit('continue;', ind)
            return
        if isinstance(s, ast.Break):
            self.emit('break;', ind)
            return
        if isinstance(s, ast.Return):
            f = self.f
            if f.kind == 'P':
                self.emit(f'return {self.expr(s.value) if s.value is not None else "NONE"};', ind)
            elif f.kind == 'C':
                if s.value is not None:
                    vals = s.value.elts if isinstance(s.value, ast.Tuple) else [s.value]
                    if [v.id for v in vals] != list(f.sig[1]):
                        raise Unsupported(f'{f.name}: возврат не по выходам')
                for r in f.sig[1]:
                    self.emit(f'R->{r} = {r};', ind)
                self.emit('return;', ind)
            else:
                self.emit('return;', ind)
            return
        if isinstance(s, ast.Raise):
            c = s.exc
            kind = c.func.id
            arg = self.expr(c.args[0]) if c.args else '0u'
            if kind == 'Yield':
                self.emit(f'ms_yield(R, {arg});', ind)
            else:
                self.emit(f'ms_fatal("{kind} {self.f.name}", {arg});', ind)
            return
        if isinstance(s, ast.Try):
            # Планировщик: вызов функции задачи ловит её досрочный возврат (Yield).
            h = s.handlers[0]
            if not (isinstance(h.type, ast.Name) and h.type.id == 'Yield'):
                raise Unsupported('try не для Yield')
            self.emit('{', ind)
            self.emit('uint32_t _yv = ms_try(R, [&]() {', ind + 1)
            self.loops.append(None)          # из лямбды за её пределы goto нет
            self.in_lambda += 1
            self.stmts(s.body, ind + 2)
            self.in_lambda -= 1
            self.loops.pop()
            self.emit('});', ind + 1)
            self.emit('if (_yv != NONE) {', ind + 1)
            self.in_lambda += 1              # возврат goto сюда перескочил бы инициализацию _yv
            self.stmts(h.body, ind + 2)
            self.in_lambda -= 1
            self.emit('}', ind + 1)
            self.emit('}', ind)
            return
        raise Unsupported(f'оператор {type(s).__name__}')

    def function(self, f):
        self.f = f
        # A helper may inherit the LSPC address in a register. Restricting
        # provenance to functions containing literal port addresses loses
        # general sprite writers. The inline guard adds context only at LSPC.
        self.graphics_writer = f.addr is not None
        self.group_hooks=0
        self.out = []
        self.loops, self.leaf_label, self.nloop = [], {}, 0
        self.cold_out, self.nret, self.in_cold, self.in_lambda = [], 0, False, 0
        self.if_ord = {id(n): k for k, n in enumerate(n for n in ast.walk(f.node) if isinstance(n, ast.If))}
        names = set()
        for n in ast.walk(f.node):
            if isinstance(n, ast.Name) and isinstance(n.ctx, ast.Store):
                names.add(n.id)
            elif isinstance(n, ast.NamedExpr):
                names.add(n.target.id)
        params = set(f.params)
        if f.kind == 'C':
            ins, outs = f.sig
            params |= set(ins) | set(outs)
        loc = sorted(names - f.globals - params - {'_y'})
        self.locs = (params | set(loc)) - f.globals
        self.emit(f'{f.proto(False)} {{', 0)
        if f.kind == 'L':
            for k, r in enumerate(f.ld_names()):
                self.emit(f'o{k} = R->{r};', 1)
            self.emit('}', 0)
            return '\n'.join(self.out)
        if f.kind == 'C':
            ins, outs = f.sig
            regs_c = [r for r in REGN if r in ins or r in outs]
            decl = [f'{r} = R->{r}' if r in ins else f'{r} = 0' for r in regs_c] + [f'{n} = 0' for n in loc]
            if decl:
                self.emit('uint32_t ' + ', '.join(decl) + ';', 1)
        elif loc:
            self.emit('uint32_t ' + ', '.join(f'{n} = 0' for n in loc) + ';', 1)
        if f.addr==0x013624 and f.kind=='C':self.emit('if (native_palette_fade(R)) return;',1)
        if f.addr==0x05b370 and f.kind=='C':self.emit('GraphicsGroupScope _graphics_group(R);',1)
        self.prof(f'{f.name} -1 F', 1)
        self.stmts(f.node.body, 1)
        if f.addr==0x05b370 and f.kind=='C' and self.group_hooks!=2:raise RuntimeError('Review native sprite queue group boundaries')
        if f.kind == 'P':
            self.emit('return NONE;', 1)
        elif self.cold_out:
            self.emit('return;', 1)
        self.emit_cold()
        self.emit('}', 0)
        return '\n'.join(self.out)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--src', type=Path, default=ROOT / 'build/lift/mslug_code.py')
    ap.add_argument('--out', type=Path, default=ROOT / 'build/cpp')
    ap.add_argument('--profile', action='store_true',
                    help='счётчики веток для ms_host (ms_prof.cpp, ms_prof_keys.txt); холодные ветки не выносятся')
    # Вынос редких веток по умолчанию выключен: в эмуляторе (21.11.2026) ветки, ни разу не
    # исполненные в профиле, дали ±0 промахов кэша команд логики, а ветки ≤2% входов — +5%.
    ap.add_argument('--cold', type=Path, default=None,
                    help='вынести в конец функций ветки из списка tools/cold_branches.py (опыт)')
    a = ap.parse_args()
    tree = ast.parse(a.src.read_text(encoding='utf-8'))
    sigs = {}
    sets = {}
    entry = {}
    cleanf = {}
    fnodes = []
    for n in tree.body:
        if isinstance(n, ast.FunctionDef) and n.name.startswith(('f_', 'g_', '_st_', '_ld_')):
            fnodes.append(n)
        elif isinstance(n, ast.Assign) and isinstance(n.targets[0], ast.Name):
            name = n.targets[0].id
            if name == 'REGSIG':
                sigs = {k: (tuple(v[0]), tuple(v[1])) for k, v in ast.literal_eval(n.value).items()}
            elif name.startswith('L_'):
                sets[name] = sorted(ast.literal_eval(n.value.args[0]))
        elif isinstance(n, ast.Expr) and isinstance(n.value, ast.Call) and isinstance(n.value.func, ast.Attribute):
            target = n.value.func.value.id
            d = n.value.args[0]
            for k, v in zip(d.keys, d.values):
                addr = ast.literal_eval(k)
                if target == 'ENTRY':
                    fn = v.elts[0]
                    entry[addr] = ('clean', fn.args[0].id) if isinstance(fn, ast.Call) else ('plain', fn.id)
                elif target == 'CLEANF':
                    cleanf[addr] = v.id
    st_regs = {n.name: [a.arg[1:] for a in n.args.args] for n in fnodes if n.name.startswith('_st_')}
    fnodes = [n for n in fnodes if not n.name.startswith(('_st_', '_ld_'))]
    funcs = [Func(n, sigs) for n in fnodes]
    # Функции, которые идут каждый кадр (assets/cpp-hot-functions.txt, адреса 68000 по профилю
    # кэша в эмуляторе), — первыми: они попадают в модуль 0 вместе с одной копией помощников
    # ms_rt (rb/rw/rl/…). Кэш команд ESP32-S3 — 16 КБ; по модели промахов на 20% меньше, чем
    # когда тот же код и четыре копии помощников разбросаны по модулям. Остальной порядок прежний.
    hot_path = ROOT / 'assets/cpp-hot-functions.txt'
    if hot_path.exists():
        hot = {int(t, 16) for t in hot_path.read_text(encoding='ascii').split()}
        funcs = [f for f in funcs if f.addr in hot] + [f for f in funcs if f.addr not in hot]
        print(f'горячих функций первыми: {sum(1 for f in funcs if f.addr in hot)}')
    byname = {f.name: f for f in funcs}
    # Внутренние метки функций с регистрами в параметрах по адресу не вызывают.
    entry = {k: v for k, v in entry.items() if not (v[0] == 'plain' and byname[v[1]].kind == 'C')}
    a.out.mkdir(parents=True, exist_ok=True)
    em = Emitter(sigs)
    em.st_regs = st_regs
    em.profile = [] if a.profile else None
    em.cold = em.cold_funcs = None
    em.moved = 0
    if not a.profile and a.cold is not None:
        lines = a.cold.read_text(encoding='utf-8').splitlines()
        em.cold = {l for l in lines if l and not l.startswith('#') and not l.endswith(' F')}
        em.cold_funcs = {l.split()[0] for l in lines if l.endswith(' F')}
    for old in a.out.glob('ms_*'):
        old.unlink()
    # ---- раскладка по файлам и модулям ----
    # Модуль MSCODE4 (assets/cpp-iram-functions.txt): самые горячие функции логики по промахам
    # кэша команд на байт. Прошивка (ABI minor 19+) кладёт его код во внутреннее ОЗУ ESP, мимо
    # кэша команд 16 КБ; на старой — в PSRAM, как остальные. Функции системы (HOOKS) — не сюда.
    iram_path = ROOT / 'assets/cpp-iram-functions.txt'
    iram = set()
    if iram_path.exists():
        iram = {t for t in iram_path.read_text(encoding='utf-8').split() if not t.startswith('#')}
        iram -= {f'f_{h:06X}' for h in HOOKS}
    iram_funcs = [f for f in funcs if f.name in iram]
    main_funcs = [f for f in funcs if f.name not in iram]
    modules = MODULES + (1 if iram_funcs else 0)
    chunk = (len(main_funcs) + FILES - 1) // FILES
    per_mod = FILES // MODULES
    owner = {}                       # имя C++ -> модуль (APP — приложение)
    filef = []
    for k in range(FILES):
        part = main_funcs[k * chunk:(k + 1) * chunk]
        filef.append(part)
        for f in part:
            f.file, f.mod = k, k // per_mod
            owner[f.cname()] = f.mod
    if iram_funcs:
        filef.append(iram_funcs)
        for f in iram_funcs:
            f.file, f.mod = FILES, MODULES
            owner[f.cname()] = f.mod
        print(f'MSCODE{MODULES} (внутреннее ОЗУ): {len(iram_funcs)} функций')
    sysnames = {f'f_{h:06X}': byname[f'f_{h:06X}'] for h in HOOKS}
    for n in sysnames:
        owner[n] = APP
    proto_of = {f.cname(): f for f in funcs}
    proto_of.update(sysnames)        # у версии системы тот же прототип, что у версии игры

    def refs(f):
        out = set()
        for n in ast.walk(f.node):
            if isinstance(n, ast.Name) and n.id in owner and n.id != f.name:
                out.add(n.id)
        return out
    uses = {f.cname(): refs(f) for f in funcs}
    setuse = {f.cname(): sorted({n.id for n in ast.walk(f.node) if isinstance(n, ast.Name) and n.id in sets}) for f in funcs}
    # что зовёт система (cpp/ms_system.cpp)
    sys_src = (ROOT / 'cpp/ms_system.cpp').read_text(encoding='utf-8')
    app_uses = {m for m in re.findall(r'\b[fg]_[0-9A-F]{6}(?:_game)?\b', sys_src) if owner.get(m, APP) != APP}
    # ---- номера в общей таблице ms_funcs ----
    exports = set(app_uses) | set(sysnames)
    for f in funcs:
        for n in uses[f.cname()]:
            if owner[n] != f.mod:
                exports.add(n)
    thunks = []                      # (имя, модуль, текст, функция)
    # Переходники входов по адресу холодные: для функций MSCODE4 — в модуле 0 (зовут её через
    # таблицу), чтобы не занимать внутреннее ОЗУ.
    def thunk_module(f):
        if f.mod == MODULES:
            exports.add(f.cname())
            return 0
        return f.mod
    for addr, (how, fn) in sorted(entry.items()):
        f = byname[fn]
        if how == 'plain':
            exports.add(f.cname())
            continue
        if f.kind == 'V':
            body = f'static uint32_t ce_{addr:06X}(Regs* R, uint32_t) {{ {fn}(R); return pop4(R); }}'
        else:
            body = (f'static uint32_t ce_{addr:06X}(Regs* R, uint32_t) {{ uint32_t sp0 = R->a7; uint32_t r = {fn}(R, {lit(f.defaults.get("b", addr))}); '
                    f'if (r != NONE) {{ r = jumps(R, r, sp0); if (r != NONE) return r; }} return pop4(R); }}')
        # Последнее — имя, которое переходник действительно зовёт: у подменённой системой функции (HOOKS) это
        # версия системы f_X, а не f_X_game; её заглушку модуль должен получить, даже если код игры зовёт
        # эту функцию только по адресу ($1C44).
        thunks.append((f'ce_{addr:06X}', thunk_module(f), body, fn))
    for addr, fn in sorted(cleanf.items()):
        f = byname[fn]
        if f.kind == 'V':
            body = f'static uint32_t cf_{addr:06X}(Regs* R) {{ {fn}(R); return NONE; }}'
        else:
            body = f'static uint32_t cf_{addr:06X}(Regs* R) {{ return {fn}(R, {lit(f.defaults.get("b", addr))}); }}'
        thunks.append((f'cf_{addr:06X}', thunk_module(f), body, fn))
    ids = {}

    for n in sorted(exports, key=lambda n: (owner[n], n)):
        ids[n] = len(ids)
    for n, m, _, _ in thunks:
        ids[n] = len(ids)
        owner[n] = m
    head = '// Сгенерировано tools/lift_cpp.py из build/lift/mslug_code.py. Не править.'

    def stub(n):
        """Вызов функции другого модуля (или приложения) через ms_funcs."""
        f = proto_of[n]
        ps = f.cparams(True).split(', ')
        types = ', '.join(p.split(' = ')[0].rsplit(' ', 1)[0] for p in ps)
        args = ', '.join(p.split(' = ')[0].rsplit(' ', 1)[1].lstrip('&*') for p in ps)
        ret = f.ret_type()
        call = f'reinterpret_cast<{ret} (*)({types})>(ms_funcs[{ids[n]}])({args})'
        return f'static inline {f.proto(True, n)} {{ {"return " if ret != "void" else ""}{call}; }}'

    for m in range(modules):
        mine = [f for f in funcs if f.mod == m]
        imports = sorted({n for f in mine for n in uses[f.cname()] if owner[n] != m} |
                         {target for _, mm, _, target in thunks if mm == m and owner[target] != m})
        h = [head, '#pragma once', '#include "ms_rt.h"', 'namespace ms {', f'// модуль {m}: свои функции']
        h += [f'{f.proto(True)};' for f in mine]
        h.append('// чужие: через общую таблицу')
        h += [stub(n) for n in imports]
        h.append('}')
        (a.out / f'ms_mod{m}.h').write_text('\n'.join(h) + '\n', encoding='utf-8')
        r = [head, f'#include "ms_mod{m}.h"', 'namespace ms {']
        r += [body for n, mm, body, _ in thunks if mm == m]
        # Регистрация — таблицей в данных (PSRAM), а не кодом: у MSCODE4 код лежит во внутреннем ОЗУ.
        mine_ids = [(n, i) for n, i in sorted(ids.items(), key=lambda x: x[1]) if owner[n] == m]
        r.append(f'void* ms_fn_{m}[] = {{   // не static: иначе GCC кладёт неизменяемый массив в .rodata, а ld не берёт туда перемещения')
        r += [f'    reinterpret_cast<void*>({n}),' for n, _ in mine_ids]
        r.append('};')
        r.append(f'static const uint32_t ms_id_{m}[] = {{' + ', '.join(str(i) for _, i in mine_ids) + '};  // 32 бита: прошивка пакует .rodata встык с .bss')
        r.append(f'static_assert(sizeof ms_id_{m} / sizeof ms_id_{m}[0] == sizeof ms_fn_{m} / sizeof ms_fn_{m}[0]);')
        r.append(f'void ms_register_{m}(void** t) {{')
        r.append(f'    for (unsigned k = 0; k < sizeof ms_id_{m} / sizeof ms_id_{m}[0]; ++k) t[ms_id_{m}[k]] = ms_fn_{m}[k];')
        r.append('}')
        r.append('}')
        r += ['#ifdef MS_MODULE',
              '// Вход ELF-модуля VDAC4: argv[1] — RtApi приложения.',
              'namespace ms { const RtApi* ms_api; void** ms_funcs; }',
              'extern "C" int app_main(int argc, char** argv) {',
              '    if (argc < 2 || !argv[1]) return 0;',
              '    ms::ms_api = reinterpret_cast<const ms::RtApi*>(argv[1]);',
              '    if (ms::ms_api->version != ms::RT_API_VERSION || !ms::ms_api->funcs) return 0;',
              f'    ms::ms_funcs = ms::ms_api->funcs; ms::ms_register_{m}(ms::ms_funcs); return 1;',
              '}',
              '#endif']
        (a.out / f'ms_reg{m}.cpp').write_text('\n'.join(r) + '\n', encoding='utf-8')
    bad = 0
    for k in range(len(filef)):
        m = filef[k][0].mod if filef[k] else k // per_mod
        body = [head, f'#include "ms_mod{m}.h"', 'namespace ms {']
        if a.profile:
            body.append('extern uint32_t ms_prof[];')
        if any(f.addr==0x013624 for f in filef[k]):
            body.insert(2, '#include "ms_palette_fade.h"')
        used_sets = sorted({sn for f in filef[k] for sn in setuse[f.cname()]})
        for name in used_sets:
            arr = name.lower() + '_v'
            vals = sets[name]
            body.append(f'static const uint32_t {arr}[] = {{{", ".join(lit(v) for v in vals)}}};')
            # Не const: указатель с перемещением должен лежать в записываемых данных — модули
            # кода собираются без -fPIC, и ld для Xtensa не берёт перемещения в .rodata.
            body.append(f'static Set {name} = {{{arr}, {len(vals)}}};')
        for f in filef[k]:
            try:
                body.append(em.function(f))
            except Unsupported as e:
                bad += 1
                print(f'{f.name}: {e}')
        body.append('}')
        (a.out / f'ms_code_{k:02d}.cpp').write_text('\n'.join(body) + '\n', encoding='utf-8')
    if a.profile:
        # ms_host пишет счётчики в файл из MS_PROF_OUT при выходе; ключи — в ms_prof_keys.txt
        (a.out / 'ms_prof_keys.txt').write_text('\n'.join(em.profile) + '\n', encoding='ascii')
        (a.out / 'ms_prof.cpp').write_text('\n'.join([
            head, '#include <cstdint>', '#include <cstdio>', '#include <cstdlib>',
            f'namespace ms {{ uint32_t ms_prof[{max(1, len(em.profile))}]; }}',
            'namespace { struct Dump { ~Dump() {',
            '    const char* path = std::getenv("MS_PROF_OUT"); if (!path) return;',
            '    if (FILE* f = std::fopen(path, "w")) {',
            f'        for (unsigned i = 0; i < {len(em.profile)}u; ++i) std::fprintf(f, "%u\\n", unsigned(ms::ms_prof[i]));',
            '        std::fclose(f);', '    }', '} } dump; }']) + '\n', encoding='utf-8')
    # ---- приложение: таблицы входов, вызовы системы в код игры ----
    imp = [head, '#pragma once', '#include "ms_rt.h"', 'namespace ms {']
    imp += [f'{proto_of[n].proto(True, n)};' for n in sorted(sysnames)]
    imp += [stub(n) for n in sorted(app_uses)]
    imp += [f'constexpr unsigned MS_FUNC_COUNT = {len(ids)};', f'constexpr unsigned MS_MODULES = {modules};']
    imp += [f'void ms_register_{m}(void** t);' for m in range(modules)]
    imp.append('inline void ms_register_modules(void** t) { ' + ' '.join(f'ms_register_{m}(t);' for m in range(modules)) + ' }  // ПК: все модули в одной программе')
    imp += ['void ms_register_app(void** t);', '}']
    (a.out / 'ms_imports.h').write_text('\n'.join(imp) + '\n', encoding='utf-8')
    t = [head, '#include "ms_imports.h"', 'namespace ms {',
         'extern const TableRef ENTRY_TABLE[], CLEAN_TABLE[];', 'extern const unsigned ENTRY_COUNT, CLEAN_COUNT;']
    t.append('const TableRef ENTRY_TABLE[] = {')
    for addr, (how, fn) in sorted(entry.items()):
        key = byname[fn].cname() if how == 'plain' else f'ce_{addr:06X}'
        t.append(f'    {{{lit(addr)}, {ids[key]}}},')
    t.append('};')
    t.append(f'const unsigned ENTRY_COUNT = {len(entry)};')
    t.append('const TableRef CLEAN_TABLE[] = {')
    for addr in sorted(cleanf):
        t.append(f'    {{{lit(addr)}, {ids[f"cf_{addr:06X}"]}}},')
    t.append('};')
    t.append(f'const unsigned CLEAN_COUNT = {len(cleanf)};')
    t.append('void ms_register_app(void** t) {')
    for n in sorted(sysnames):
        t.append(f'    t[{ids[n]}] = reinterpret_cast<void*>({n});')
    t.append('}')
    t.append('}')
    (a.out / 'ms_tables.cpp').write_text('\n'.join(t) + '\n', encoding='utf-8')
    for m in range(modules):
        own = sum(1 for n in ids if owner[n] == m)
        print(f'модуль {m}: {sum(1 for f in funcs if f.mod == m)} функций, в таблице {own}')
    print(f'{len(funcs)} функций, {len(entry)} входов, {len(cleanf)} обычных, {len(sets)} наборов меток; '
          f'в ms_funcs {len(ids)}; не переведено: {bad}; прямых переходов goto: {em.gotos}; '
          f'холодных веток вынесено: {em.moved}' + (f'; счётчиков профиля: {len(em.profile)}' if a.profile else ''))


if __name__ == '__main__':
    main()
