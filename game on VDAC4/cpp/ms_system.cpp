// Запуск игры без аркадного BIOS: то, что игре нужно от системы. Один в один
// с python/mslug/system.py.
//   * команды игры: 0 — подготовка, 2 — заставка/демо (возврат по SYSTEM_RETURN);
//   * каждый кадр — опрос кнопок (SYSTEM_IO); огонь вне игры — старт (как в R-Type);
//   * монет, кредитов и карты памяти нет; продолжения бесконечные;
//   * экран OPTION: громкость музыки и эффектов; Esc — главное меню.
#include "ms_imports.h"
#include "ms_board.h"
#include <csetjmp>
#include <cstring>

namespace ms {

namespace {
constexpr uint32_t SYSTEM_RETURN = 0xC00444, SYSTEM_IO = 0xC0044A, CREDIT_CHECK = 0xC00450, CREDIT_DOWN = 0xC00456;
constexpr uint32_t CARD = 0xC00468, CARD_ERROR = 0xC0046E;
constexpr uint32_t USER = 0x122, PLAYER_START = 0x128;
constexpr uint32_t STACK = 0x10F300;
constexpr uint32_t RET = 0xFFFFFE;          // адрес возврата для вызова игры из системы
// переменные системы в ОЗУ игры
constexpr uint32_t SYSTEM_MODE = 0xFD80, MVS_FLAG = 0xFD82, COUNTRY = 0xFD83, GAME_DIP = 0xFD84;
constexpr uint32_t P1 = 0xFD94, P2 = 0xFD9A, STATCURNT = 0xFDAC, STATCHANGE = 0xFDAD;
constexpr uint32_t USER_REQUEST = 0xFDAE, USER_MODE = 0xFDAF, START_FLAG = 0xFDB4, PLAYER_MOD = 0xFDB6;
constexpr uint32_t CARD_RESULT = 0xFDC6;
constexpr uint32_t MISSION_MUSIC = 0x28DF00, MUSIC_MISSION = 0x6ECF;   // таблица музыки миссий, номер миссии
constexpr uint32_t CONTINUES[2] = {0x81BF, 0x81C0};     // BCD, бесконечные
constexpr uint8_t CONTINUES_FULL = 0x09;
constexpr uint32_t CREDITS_LINE_FLAGS = 0x81BE;
constexpr uint8_t DIP_DEFAULTS[16] = {0xff, 0xff, 0xff, 0xff, 0x03, 0xff, 0x01, 0x03, 0x00, 0x01, 0x01, 0, 0, 0, 0, 0};
constexpr uint8_t USA = 1;                  // английский без выбора языка

jmp_buf command_jb;                         // SYSTEM_RETURN: команда кончилась
jmp_buf menu_jb;                            // Esc: в главное меню
bool to_menu;

uint32_t held, consumed, fire_lock[2];

void pad(Regs* R, uint32_t base, uint32_t current) {
    uint8_t* M = R->M;
    uint32_t prev = M[base + 2];
    uint32_t change = current & ~prev;
    M[base + 1] = uint8_t(prev);
    M[base + 2] = uint8_t(current);
    M[base + 3] = uint8_t(change);
    uint32_t dirs = current & 0x0F;          // автоповтор — только у направлений
    if (change) { M[base + 4] = uint8_t(change); M[base + 5] = 16; }
    else if (dirs && M[base + 5] > 1) { M[base + 5] -= 1; M[base + 4] = 0; }
    else if (dirs) { M[base + 4] = uint8_t(dirs); M[base + 5] = 8; }
    else M[base + 4] = 0;
}

void call_game(Regs* R, uint32_t addr) {
    uint32_t sp = R->a7;
    push4(R, RET);
    uint32_t r = CALL(R, addr);
    if (r != RET) settle(R, r, RET, sp);
}

uint32_t system_return(Regs*, uint32_t) { longjmp(command_jb, 1); }

uint32_t system_io(Regs* R, uint32_t) {
    uint8_t* M = R->M;
    for (uint32_t a : CONTINUES) M[a] = CONTINUES_FULL;
    // огонь вне игры — старт; огонь, которым начали, скрыт от игры, пока его держат
    bool playing = M[USER_MODE] == 2;
    uint32_t pads[2] = {inputs.p1, inputs.p2};
    for (int k = 0; k < 2; ++k) if (!(pads[k] & 0x10)) fire_lock[k] = 0;
    bool fire1 = (pads[0] & 0x10) && !fire_lock[0] && (!playing || M[PLAYER_MOD] != 1);
    bool fire2 = (pads[1] & 0x10) && !fire_lock[1] && (!playing || M[PLAYER_MOD + 1] != 1);
    uint32_t stat = ((inputs.start1 || fire1) ? 1 : 0) | ((inputs.start2 || fire2) ? 4 : 0);
    uint32_t change = stat & ~held;
    held = stat;
    consumed &= stat;
    if (to_menu && !playing) { to_menu = false; change |= 1; }
    for (int player = 0; player < 2; ++player) {
        uint32_t bit = player ? 4 : 1;
        if (!(change & bit) || (playing && M[PLAYER_MOD + player] == 1)) continue;
        consumed |= bit;
        if (player ? fire2 : fire1) fire_lock[player] = 1;
        M[START_FLAG] |= uint8_t(1 << player);
        M[USER_MODE] = 2;
        M[STATCURNT] = M[STATCHANGE] = 0;
        call_game(R, PLAYER_START);
    }
    M[STATCURNT] = uint8_t(stat & ~consumed);
    M[STATCHANGE] = uint8_t(change & ~consumed);
    pad(R, P1, fire_lock[0] ? (pads[0] & ~0x10u) : pads[0]);
    pad(R, P2, fire_lock[1] ? (pads[1] & ~0x10u) : pads[1]);
    return pop4(R);
}

uint32_t credit_check(Regs* R, uint32_t) { return pop4(R); }      // кредитов не бывает
uint32_t credit_down(Regs* R, uint32_t) { return pop4(R); }
uint32_t card(Regs* R, uint32_t) { R->M[CARD_RESULT] = 0x80; return pop4(R); }   // карты памяти нет

void command(Regs* R, uint32_t n) {
    uint8_t* M = R->M;
    M[USER_REQUEST] = uint8_t(n);
    M[USER_MODE] = n == 0 ? 0 : 1;
    M[SYSTEM_MODE] = n == 0 ? 0x80 : 0x82;
    R->a7 = STACK;
    set_sr_g(R, 0x2700);
    TryFrame* saved = R->try_top;
    if (setjmp(command_jb) == 0) run_from(R, USER);
    R->try_top = saved;
}

void boot(Regs* R) {
    uint8_t* M = R->M;
    board_boot();
    // приглашения «INSERT COIN» / «PUSH START» — пробелами: монет нет, старт огнём
    board_patch_rom(0x1785C4, "INSERT COIN", 11);
    board_patch_rom(0x1785D0, "PUSH START", 10);
    std::memcpy(M + GAME_DIP, DIP_DEFAULTS, 16);
    M[COUNTRY] = USA;
    M[MVS_FLAG] = 0;                         // домашний Neo Geo
}

// ---- экран OPTION ----
// Игра рисует LEVEL (ряд 11), HERO (15), EXIT (23) крупным шрифтом (буква —
// 2×2 клетки fix-слоя); курсор — по таблице адресов fix-слоя ((a6)+128), номер
// последнего пункта — (a6)+122, курсор — (a6)+120. Шаг 4 ряда, блок по центру:
// OPTION 5, LEVEL 9, HERO 13, MUSIC 17, SFX 21, EXIT 25.
constexpr uint32_t OPT_TABLE = 0xF400, OPT_TEXT = 0xF420;
constexpr uint32_t MOVE[4][2] = {{7, 5}, {11, 9}, {15, 13}, {23, 25}};   // OPTION, LEVEL, HERO, EXIT
constexpr uint32_t ROW_MUSIC = 17, ROW_SFX = 21, VALUE_X = 23;
constexpr uint32_t CURSOR_ROWS[5] = {9, 13, ROW_MUSIC, ROW_SFX, 25};
constexpr uint32_t ITEM_MUSIC = 2, ITEM_SFX = 3, ITEM_EXIT = 4;
constexpr uint16_t BLANK = 0x00FF;

uint32_t fix(uint32_t x, uint32_t y) { return 0x7000 + x * 32 + y; }

void lift_rows(uint32_t x0, uint32_t x1, uint32_t src, uint32_t dst) {
    uint16_t* v = board_vram();
    for (uint32_t x = x0; x < x1; ++x) {
        uint16_t top = v[fix(x, src)], bottom = v[fix(x, src + 1)];
        v[fix(x, src)] = v[fix(x, src + 1)] = BLANK;
        v[fix(x, dst)] = top; v[fix(x, dst + 1)] = bottom;
    }
}

// Вызов функции игры от системы, как call_c в Python: регистры — из общих,
// результаты не нужны (общие регистры после вызова — прежние).
template <class F> void call_quiet(Regs* R, F f) {
    Regs saved = *R;
    f();
    uint8_t* m = R->M; TryFrame* t = R->try_top; uint32_t sp = R->a7;
    *R = saved; R->M = m; R->try_top = t; R->a7 = sp;
}

void text(Regs* R, uint32_t x, uint32_t y, const char* s, bool big) {
    unsigned n = unsigned(std::strlen(s));
    std::memcpy(R->M + OPT_TEXT, s, n); R->M[OPT_TEXT + n] = 0xFF;
    call_quiet(R, [&] {
        R->d1 = 4; R->a1 = fix(x, y); R->a2 = 0x100000 + OPT_TEXT;
        if (big) f_04784C(R); else f_0477FC(R);
    });
}

void value(Regs* R, int which) {
    char s[4]; int level = sound_volume(which);
    s[0] = char('0' + (level >= 10 ? 1 : level)); s[1] = level >= 10 ? '0' : ' '; s[2] = 0;
    text(R, VALUE_X, which == VOL_MUSIC ? ROW_MUSIC : ROW_SFX, s, true);
}

bool table_installed(Regs* R) { return rl(R, R->a6 + 128) == 0x100000 + OPT_TABLE; }

void options_setup(Regs* R, uint32_t base) {
    uint8_t* M = R->M;
    for (unsigned k = 0; k < 5; ++k) {
        uint32_t w = 0x7000 + 8 * 32 + CURSOR_ROWS[k];
        M[OPT_TABLE + 2 * k] = uint8_t(w >> 8); M[OPT_TABLE + 2 * k + 1] = uint8_t(w);
    }
    wl(R, base + 128, 0x100000 + OPT_TABLE);
    ww(R, base + 122, ITEM_EXIT);
    for (auto& m : MOVE) lift_rows(8, 38, m[0], m[1]);
    text(R, 11, ROW_MUSIC, "MUSIC", true);
    text(R, 11, ROW_SFX, "SFX", true);
    value(R, VOL_MUSIC);
    value(R, VOL_SFX);
}
}  // namespace

// Подмены функций игры (tools/lift_cpp.py: их версия игры — f_X_game).

// Музыка в демонстрации. Музыку миссии игра заказывает только в настоящей игре: $1C44 при USER_MODE 2 ведёт
// через отсчёт к задаче $7A970, а та — к $4707E (номер из таблицы $28DF00 по номеру миссии в $6ECF, заказ —
// $2352). В демонстрации (USER_MODE 1) $1C44 выполняется один раз на её заход, но этот путь пропускает. Заказываем
// ту же музыку тем же входом $2352: он сам проверяет DEMO SOUND. Командой 04 игра глушит звук и в начале,
// и в конце демонстрации, поэтому музыка звучит ровно в ней (проверено на Python-версии: заказ на кадре 895,
// музыка с 898, тишина с 3506; следующий заход — снова).
uint32_t f_001C44(Regs* R, uint32_t b) {
    if (R->M[USER_MODE] == 1)
        call_quiet(R, [&] { R->d0 = rw(R, MISSION_MUSIC + 2 * (R->M[MUSIC_MISSION] & 7)); f_002352(R); });
    return f_001C44_game(R, b);
}

void f_052050(Regs* R) {
    // строка «CREDITS xx» не нужна: продолжения бесконечные; регистры не меняются
    R->M[CREDITS_LINE_FLAGS] &= uint8_t(~3);
}

uint32_t f_099CEE(Regs* R, uint32_t b) {
    uint8_t* M = R->M;
    uint32_t base = R->a6;
    if (!table_installed(R)) {
        options_setup(R, base);
        call_quiet(R, [&] { R->a6 = base; f_099F3A(R); });     // курсор по новой таблице
    }
    uint32_t keys = M[0xE215] ? M[0xE215] : M[0xE21B];      // нажатия, как их читает меню игры
    uint32_t cur = rw(R, base + 120);
    if ((keys & 0x0C) && (cur == ITEM_MUSIC || cur == ITEM_SFX)) {
        int which = cur == ITEM_MUSIC ? VOL_MUSIC : VOL_SFX;
        sound_set_volume(which, sound_volume(which) + ((keys & 0x08) ? 1 : -1));
        value(R, which);
        return NONE;
    }
    return f_099CEE_game(R, b);
}

void f_099FD2(Regs* R) {
    f_099FD2_game(R);
    if (table_installed(R)) lift_rows(VALUE_X, 38, MOVE[1][0], MOVE[1][1]);
}

void f_099FF2(Regs* R) {
    f_099FF2_game(R);
    if (table_installed(R)) lift_rows(VALUE_X, 38, MOVE[2][0], MOVE[2][1]);
}

void system_to_menu() { longjmp(menu_jb, 1); }

void system_run(Regs* R) {
    set_override(SYSTEM_RETURN, system_return);
    set_override(SYSTEM_IO, system_io);
    set_override(CREDIT_CHECK, credit_check);
    set_override(CREDIT_DOWN, credit_down);
    set_override(CARD, card);
    set_override(CARD_ERROR, card);
    if (setjmp(menu_jb)) {
        // Esc: как после включения, затем сразу главное меню
        std::memset(R->M, 0, 0x10000);
        std::memset(board_vram(), 0, 0x10000 * 2);
        to_menu = true;
        R->try_top = nullptr;
    }
    boot(R);
    command(R, 0);
    for (;;) command(R, 2);
}

}  // namespace ms
