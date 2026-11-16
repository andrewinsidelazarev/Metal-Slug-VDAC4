"""Запуск игры без аркадного BIOS: что игре нужно от системы — на Python.

Аркадный BIOS (тесты платы, часы, монеты, кредиты, заставка NEO·GEO, меню
оператора) не исполняется вовсе. Игре от системы нужно немного:

  * вызвать её команды: 0 — подготовка, 2 — заставка/демо (игра сама
    крутит титул и демо и возвращается по SYSTEM_RETURN, когда цикл кончился);
  * каждый кадр — опрос кнопок (SYSTEM_IO): текущее, нажатое, автоповтор;
  * старт: Start запускает игру сразу, без монет и кредитов (PLAYER_START);
  * карта памяти: её нет.

Вывод текста (MESS_OUT) и очистка fix-слоя (FIX_CLEAR) — обычные функции,
переведённые вместе с игрой; к аркаде они отношения не имеют.
"""
import os
from . import hardware as hw

SYSTEM_RETURN, SYSTEM_IO, CREDIT_CHECK, CREDIT_DOWN = 0xC00444, 0xC0044A, 0xC00450, 0xC00456
CARD, CARD_ERROR = 0xC00468, 0xC0046E
USER, PLAYER_START = 0x122, 0x128
STACK = 0x10F300
RET = 0xFFFFFE          # адрес возврата для вызова игры из системы: в код не попадает

# Переменные системы в ОЗУ игры ($10FD80-...), которые игра читает.
SYSTEM_MODE, MVS_FLAG, COUNTRY = 0xFD80, 0xFD82, 0xFD83
GAME_DIP = 0xFD84            # 16 байт настроек игры: время, жизни, сложность...
P1, P2 = 0xFD94, 0xFD9A      # статус, прежнее, текущее, нажатое, повтор, таймер
STATCURNT, STATCHANGE = 0xFDAC, 0xFDAD
USER_REQUEST, USER_MODE = 0xFDAE, 0xFDAF
START_FLAG, PLAYER_MOD = 0xFDB4, 0xFDB6
CARD_RESULT = 0xFDC6
# Домашняя версия считает продолжения («CREDITS 04») — у нас их сколько угодно.
CONTINUES = (0x81BF, 0x81C0)     # BCD, игроки 1 и 2
CONTINUES_FULL = 0x09
CREDITS_LINE = 0x052050          # функция игры, печатающая строку «CREDITS xx»
CREDITS_LINE_FLAGS = 0x81BE      # биты 0-1: показать/стереть строку

# Строки приглашений в банке ПЗУ ($2785C4 и $2785D0 = P[$1785C4], P[$1785D0]).
PROMPTS = ((0x1785C4, b'INSERT COIN'), (0x1785D0, b'PUSH START'))

# Настройки игры такие же, как ставит BIOS по умолчанию (сложность, жизни, время).
DIP_DEFAULTS = bytes.fromhex('ffffffff03ff01030001010000000000')
USA = 1                 # английский без выбора языка (LANGUAGE — только у европейской версии)


class SystemReturn(Exception):
    """Игра закончила команду (SYSTEM_RETURN)."""


def install(code):
    """Подменяет обращения игры к BIOS функциями этого модуля."""
    M = hw.M

    def ret():
        return code.pop4()

    def system_return(b=SYSTEM_RETURN):
        raise SystemReturn

    def pad(base, current):
        prev = M[base + 2]
        change = current & ~prev
        M[base + 1] = prev
        M[base + 2] = current
        M[base + 3] = change
        # Автоповтор — только у направлений (листать меню); кнопки срабатывают
        # один раз на нажатие: удерживаемый огонь не «нажимается» снова.
        dirs = current & 0x0F
        if change:
            M[base + 4] = change; M[base + 5] = 16
        elif dirs and M[base + 5] > 1:
            M[base + 5] -= 1; M[base + 4] = 0
        elif dirs:
            M[base + 4] = dirs; M[base + 5] = 8
        else:
            M[base + 4] = 0

    def call_game(addr):
        sp = code.a7
        code.push4(RET)
        r = code.CALL(addr)
        if r != RET:
            code.settle(r, RET, sp)

    held = [0]          # кнопки Start (и огонь как Start) в прошлом кадре
    consumed = [0]      # нажатия, которыми система уже начала игру: игре не видны
    fire_lock = [0, 0]  # огонь игрока 1/2 стал стартом — скрыт, пока держат

    def system_io(b=SYSTEM_IO):
        board = hw.HW
        for a in CONTINUES:
            M[a] = CONTINUES_FULL
        # Как в R-Type: пока игрок не в игре (заставка, демо, продолжение), огонь — это старт.
        # Огонь, которым начали, игре не виден, пока его не отпустят: иначе меню
        # START/OPTION (оно само ищет «новые» нажатия) сразу выбирает пункт.
        playing = M[USER_MODE] == 2
        pads = (board.p1, board.p2)
        for k in (0, 1):
            if not pads[k] & 0x10:
                fire_lock[k] = 0
        fire1 = pads[0] & 0x10 and not fire_lock[0] and (not playing or M[PLAYER_MOD] != 1)
        fire2 = pads[1] & 0x10 and not fire_lock[1] and (not playing or M[PLAYER_MOD + 1] != 1)
        stat = (1 if board.start1 or fire1 else 0) | (4 if board.start2 or fire2 else 0)
        change = stat & ~held[0]
        held[0] = stat
        consumed[0] &= stat                 # отпущенная кнопка снова видна игре
        if TO_MENU[0] and not playing:
            # после Esc: сразу в главное меню (как нажатый старт игрока 1 на заставке)
            TO_MENU[0] = False
            change |= 1
        # Старт без монет: в заставке — начать игру, в игре — войти второму игроку.
        for player, bit in ((0, 1), (1, 4)):
            if not change & bit or (playing and M[PLAYER_MOD + player] == 1):
                continue
            consumed[0] |= bit              # это нажатие — наше, пока держат
            if (fire1, fire2)[player]:
                fire_lock[player] = 1
            M[START_FLAG] |= 1 << player
            M[USER_MODE] = 2
            M[STATCURNT] = M[STATCHANGE] = 0
            call_game(PLAYER_START)
        M[STATCURNT] = stat & ~consumed[0]
        M[STATCHANGE] = change & ~consumed[0]
        pad(P1, pads[0] & ~0x10 if fire_lock[0] else pads[0])
        pad(P2, pads[1] & ~0x10 if fire_lock[1] else pads[1])
        return ret()

    def credit_check(b=CREDIT_CHECK):
        return ret()        # кредитов не бывает: всегда достаточно

    def credit_down(b=CREDIT_DOWN):
        return ret()

    def card(b=CARD):
        M[CARD_RESULT] = 0x80   # карты памяти нет
        return ret()

    def no_credits_line(b=CREDITS_LINE):
        M[CREDITS_LINE_FLAGS] &= ~3
        return ret()

    def no_credits_line_plain():
        M[CREDITS_LINE_FLAGS] &= ~3

    for addr, fn in ((CREDITS_LINE, no_credits_line), (SYSTEM_RETURN, system_return), (SYSTEM_IO, system_io), (CREDIT_CHECK, credit_check),
                     (CREDIT_DOWN, credit_down), (CARD, card), (CARD_ERROR, card)):
        sig = getattr(code, 'REGSIG', {}).get(addr)
        if sig is not None:
            # регистры — параметры и результаты: заглушка с той же сигнатурой,
            # результаты — входные значения (сама заглушка регистров не меняет)
            ins_, outs_ = sig

            def plain(*args, ins_=ins_, outs_=outs_):
                no_credits_line_plain()
                vals = dict(zip(ins_, args))
                r = tuple(vals.get(n, getattr(code, n)) for n in outs_)
                return r if len(r) != 1 else r[0]
            setattr(code, f'f_{addr:06X}', plain)     # g_ (вход по адресу) вызовет её же
            continue
        if addr in getattr(code, 'CLEANF', ()):
            # обычная подпрограмма игры: вызывается без адреса возврата в памяти
            plain = no_credits_line_plain
            code.CLEANF[addr] = plain
            code.ENTRY[addr] = (code.clean_entry(plain), addr)
            setattr(code, f'f_{addr:06X}', plain)
            continue
        code.ENTRY[addr] = (fn, addr)
        setattr(code, f'f_{addr:06X}', fn)
    install_options(code)


# ---- экран OPTION: громкость музыки и эффектов ----
# Игра рисует LEVEL (ряд 11), HERO (15), EXIT (23) крупным шрифтом (буква —
# 2×2 клетки fix-слоя); позиции курсора — таблица слов (адреса fix-слоя), номер
# последнего пункта (EXIT) — (a6)+122, курсор — (a6)+120. Шаг строк — 4 ряда, как
# у игры; с MUSIC и SFX блок центрируется по вертикали (видны ряды 2..29):
# OPTION 5, LEVEL 9, HERO 13, MUSIC 17, SFX 21, EXIT 25. Нарисованное игрой
# переносится в fix-слое. Таблица курсора — в ОЗУ системы ($10F400, выше стека
# игры). Движение курсора и EXIT — код игры.
OPT_LOOP = 0x099CEE             # функция-состояние задачи экрана OPTION (каждый кадр)
OPT_TABLE = 0xF400              # 6 позиций курсора
OPT_TEXT = 0xF420               # строка для печати
# (где рисует игра, куда переносим)
MOVE_TITLE, MOVE_LEVEL, MOVE_HERO, MOVE_EXIT = (7, 5), (11, 9), (15, 13), (23, 25)
ROW_MUSIC, ROW_SFX = 17, 21
CURSOR_ROWS = (MOVE_LEVEL[1], MOVE_HERO[1], ROW_MUSIC, ROW_SFX, MOVE_EXIT[1])
LEVEL_VALUE, HERO_VALUE = 0x099FD2, 0x099FF2    # игра перерисовывает значения на старых рядах
BLANK = 0x00FF                  # пустая клетка fix-слоя
ITEM_MUSIC, ITEM_SFX, ITEM_EXIT = 2, 3, 4
VALUE_X = 23                    # колонка значений (NORMAL, 3)


def fix(x, y):
    return 0x7000 + x * 32 + y


def lift_rows(x0, x1, src, dst):
    """Перенести строку крупного шрифта (2 ряда fix-слоя) с ряда src на dst."""
    V = hw.VRAM
    for x in range(x0, x1):
        top, bottom = V[fix(x, src)], V[fix(x, src + 1)]
        V[fix(x, src)] = V[fix(x, src + 1)] = BLANK
        V[fix(x, dst)], V[fix(x, dst + 1)] = top, bottom


def install_options(code):
    from .sound import MUSIC, SFX
    M = hw.M
    orig = getattr(code, f'f_{OPT_LOOP:06X}', None)
    if orig is None or hw.HW.sound is None or not hasattr(code, 'CLEANF'):
        return

    def call_c(addr, **regs):
        fn = getattr(code, f'f_{addr:06X}')
        sig = getattr(code, 'REGSIG', {}).get(addr)
        if sig is None:                 # общие регистры
            for k, v in regs.items():
                setattr(code, k, v)
            code.CLEANF.get(addr, fn)()
            return
        fn(*[regs.get(n, getattr(code, n)) for n in sig[0]])

    def text(x, y, s, big=False):
        data = s.encode('ascii') + b'\xff'
        M[OPT_TEXT:OPT_TEXT + len(data)] = data
        call_c(0x04784C if big else 0x0477FC, a1=fix(x, y), a2=0x100000 + OPT_TEXT, d1=4)

    def value(which):
        row = ROW_MUSIC if which == MUSIC else ROW_SFX
        text(VALUE_X, row, f"{hw.HW.sound.volume[which]:<2}", big=True)

    def setup(a6):
        for k, row in enumerate(CURSOR_ROWS):
            w = 0x7000 + 8 * 32 + row
            M[OPT_TABLE + 2 * k] = w >> 8; M[OPT_TABLE + 2 * k + 1] = w & 0xFF
        code.wl(a6 + 128, 0x100000 + OPT_TABLE)
        code.ww(a6 + 122, ITEM_EXIT)
        for src, dst in (MOVE_TITLE, MOVE_LEVEL, MOVE_HERO, MOVE_EXIT):
            lift_rows(8, 38, src, dst)
        text(11, ROW_MUSIC, 'MUSIC', big=True)
        text(11, ROW_SFX, 'SFX', big=True)
        value(MUSIC)
        value(SFX)

    def loop():
        a6 = code.a6
        if code.rl(a6 + 128) != 0x100000 + OPT_TABLE:
            setup(a6)
            call_c(0x099F3A, a6=a6)                 # курсор на место по новой таблице
        keys = M[0xE215] or M[0xE21B]               # нажатия, как их читает меню игры
        cur = code.rw(a6 + 120)
        if keys & 0x0C and cur in (ITEM_MUSIC, ITEM_SFX):
            which = MUSIC if cur == ITEM_MUSIC else SFX
            snd = hw.HW.sound
            snd.set_volume(which, snd.volume[which] + (1 if keys & 0x08 else -1))
            value(which)
            return None
        return orig()

    code.CLEANF[OPT_LOOP] = loop
    code.ENTRY[OPT_LOOP] = (code.clean_entry(loop), OPT_LOOP)
    setattr(code, f'f_{OPT_LOOP:06X}', loop)

    # Значения LEVEL и HERO игра перерисовывает на старых рядах — сразу переносим.
    for addr, (src, dst) in ((LEVEL_VALUE, MOVE_LEVEL), (HERO_VALUE, MOVE_HERO)):
        draw = getattr(code, f'f_{addr:06X}', None)
        if draw is None:
            continue

        def moved(*args, draw=draw, src=src, dst=dst):
            r = draw(*args)
            if code.rl(code.a6 + 128) == 0x100000 + OPT_TABLE:
                lift_rows(VALUE_X, 38, src, dst)
            return r
        setattr(code, f'f_{addr:06X}', moved)


def boot(code):
    """Плата после включения, как её оставляет BIOS игре: векторы и fix-слой
    картриджа, звуковой драйвер игры, настройки игры, стек."""
    board = hw.HW
    board.bios_vectors = 0
    board.fix_bios = 0
    if board.sound:
        board.sound.select_bios(0)
    # Приглашения «INSERT COIN» / «PUSH START» в строке состояния — пробелами:
    # монет нет, а игра начинается огнём.
    if not isinstance(hw.P, bytearray):
        hw.P = bytearray(hw.P)
    for o, text in PROMPTS:
        if hw.P[o:o + len(text)] == text:
            hw.P[o:o + len(text)] = b' ' * len(text)
    M = hw.M
    M[GAME_DIP:GAME_DIP + 16] = DIP_DEFAULTS
    M[COUNTRY] = USA
    M[MVS_FLAG] = 0          # домашний Neo Geo: без монет, кредитов и строки «LEVEL / CREDIT»


def command(code, n):
    M = hw.M
    M[USER_REQUEST] = n
    M[USER_MODE] = 0 if n == 0 else 1
    M[SYSTEM_MODE] = 0x80 if n == 0 else 0x82
    code.a7 = STACK
    code.set_sr_g(0x2700)
    try:
        code.run_from(USER)
    except SystemReturn:
        pass


class ToMenu(Exception):
    """Esc: в главное меню START/OPTION (игра заново, без заставки)."""


TO_MENU = [False]       # после сброса — сразу открыть главное меню


def in_game():
    """Хоть один игрок сейчас играет."""
    return hw.M[USER_MODE] == 2 and (hw.M[PLAYER_MOD] == 1 or hw.M[PLAYER_MOD + 1] == 1)


def run(code):
    install(code)
    while True:
        boot(code)
        try:
            command(code, 0)
            while True:
                command(code, 2)
        except ToMenu:
            # как после включения: память игры и экран — заново
            hw.M[:] = bytes(len(hw.M))
            hw.VRAM[:] = type(hw.VRAM)(hw.VRAM.typecode, bytes(len(hw.VRAM) * hw.VRAM.itemsize))
            TO_MENU[0] = True
