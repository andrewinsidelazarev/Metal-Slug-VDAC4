// Среда переведённого кода Metal Slug: то, что в Python было прелюдией
// build/lift/mslug_code.py. Процессора нет: регистры — поля структуры Regs,
// функции игры — функции C++ (build/cpp, tools/lift_cpp.py), первый параметр
// которых — указатель на общее состояние R.
#pragma once
#include <cstdint>

namespace ms {

struct TryFrame;

// Кэш строк ПЗУ программы: 8 байтов по адресу 68000 (line*8 .. +7) — как их видит 68000.
// Заполняет приложение (board_r8/16) и сбрасывает при любой смене того, что за строкой;
// модули кода читают ПЗУ из него без вызова приложения (rb/rw/rl в ms_rt.cpp).
struct RomLine { uint32_t tag; const uint8_t* data; };   // tag — адрес >> 3; пустая: NONE
constexpr unsigned ROM_LINES = 512;
// Ячейка строки: старшие биты адреса подмешаны, чтобы таблицы с шагом 4 КБ не вытесняли друг друга
inline unsigned rom_slot(uint32_t a) { return ((a >> 3) ^ (a >> 12)) & (ROM_LINES - 1); }
struct Regs {
    // регистры (общие; функции с регистрами в параметрах держат свои копии)
    uint32_t d0, d1, d2, d3, d4, d5, d6, d7, a0, a1, a2, a3, a4, a5, a6, a7;
    uint32_t X, N, Z, V, C;
    uint32_t S, IPL, OSP;
    uint32_t T0;                        // счётчик сторожа долгих циклов
    uint8_t* M;                         // 64 КБ рабочего ОЗУ ($100000)
    TryFrame* try_top;                  // где ловят досрочный возврат задачи
    uint32_t graphics_group;           // native draw-queue entry, not a CPU register
    RomLine* rom;                       // кэш строк ПЗУ (ROM_LINES); модули без него не работают
};
struct GraphicsGroupScope {
    Regs* regs;uint32_t previous;
    explicit GraphicsGroupScope(Regs* r):regs(r),previous(r->graphics_group){r->graphics_group=0;}
    ~GraphicsGroupScope(){regs->graphics_group=previous;}
};

constexpr uint32_t JUMP = 0x80000000u;  // «перейти на адрес», а не «вернуться»
constexpr uint32_t LIMIT = 400000u;
constexpr uint32_t NONE = 0xFFFFFFFFu;  // None в Python: обычный возврат подпрограммы

// ---- таблицы, сгенерированные из кода игры ----
struct Set {                            // наборы меток функции с диспетчером
    const uint32_t* v;
    unsigned n;
    bool has(uint32_t x) const {
        unsigned lo = 0, hi = n;
        while (lo < hi) { unsigned m = (lo + hi) >> 1; if (v[m] < x) lo = m + 1; else hi = m; }
        return lo < n && v[lo] == x;
    }
};
using EntryFn = uint32_t (*)(Regs*, uint32_t);
using CleanFn = uint32_t (*)(Regs*);
struct Entry { uint32_t addr; EntryFn fn; };

// Код игры разбит на модули (на VDAC4 — отдельные ELF с SD-карты). Функции,
// которые зовут из другого модуля или из приложения, и входы по адресу
// найдены по номеру в общей таблице адресов ms_funcs; каждый модуль при
// загрузке пишет туда свои функции (ms_register_K), приложение — свои.
extern void** ms_funcs;
struct TableRef { uint32_t addr, id; }; // вход по адресу 68000 -> номер в ms_funcs

// Что модуль берёт у приложения: память вне ОЗУ и переходы по адресу.
struct RtApi {
    uint32_t version;
    void** funcs;
    uint32_t (*r8)(uint32_t);
    uint32_t (*r16)(uint32_t);
    void (*w8)(uint32_t, uint32_t);
    void (*w16)(uint32_t, uint32_t);
    uint32_t (*call)(Regs*, uint32_t);
    uint32_t (*settle)(Regs*, uint32_t, uint32_t, uint32_t, const Set*);
    uint32_t (*jumps)(Regs*, uint32_t, uint32_t);
    uint32_t (*exception)(Regs*, uint32_t, uint32_t);
    uint32_t (*irq)(Regs*, uint32_t, uint32_t);
    uint32_t (*idle)(Regs*, uint32_t);
    uint32_t (*watchdog)(Regs*, uint32_t);
    void (*yield)(Regs*, uint32_t);
    void (*fatal)(const char*, uint32_t);
    uint32_t (*try_fn)(Regs*, void (*)(void*), void*);
    void (*w16_graphics)(uint32_t, uint32_t, uint32_t, uint32_t);
    const uint8_t* (*rom_line)(uint32_t);   // промах кэша строк ПЗУ: строка, если она уже в памяти
};
constexpr uint32_t RT_API_VERSION = 5; // RtApi::rom_line — короткий промах кэша строк ПЗУ

#ifdef MS_MODULE
extern const RtApi* ms_api;
#define MS_VIA(f) ms_api->f
#else
#define MS_VIA(f) ms_rt_##f
#endif
#ifdef _MSC_VER
#define MS_UNREACHABLE __assume(0)
#else
#define MS_UNREACHABLE __builtin_unreachable()
#endif

// ---- память: ОЗУ быстро, остальное — плата ----
#ifndef MS_MODULE
uint32_t board_r8(uint32_t a);          // a — 24 бита, не ОЗУ
uint32_t board_r16(uint32_t a);         // a — 24 бита, чётный, не ОЗУ
void board_w8(uint32_t a, uint32_t v);
void board_w16(uint32_t a, uint32_t v);
void board_w16_graphics(uint32_t a,uint32_t v,uint32_t writer,uint32_t owner);
const uint8_t* board_rom_line(uint32_t a);   // строка ПЗУ в кэш Regs::rom, если она уже в памяти
void board_vblank(Regs* R);             // конец кадра (ожидание кадра в коде игры)
void board_watchdog(uint32_t pc);       // цикл ожидания без отметки
[[noreturn]] void board_fatal(const char* what, uint32_t value);  // ошибка перевода: сообщить и остановить
// Входы, которые подменяет система (вызовы BIOS): проверяются раньше таблицы.
void set_override(uint32_t addr, EntryFn fn);
void run_from(Regs* R, uint32_t pc);
extern const RtApi ms_rt_api;
uint32_t ms_rt_call(Regs* R, uint32_t t);
uint32_t ms_rt_settle(Regs* R, uint32_t r, uint32_t n, uint32_t sp, const Set* loc);
uint32_t ms_rt_jumps(Regs* R, uint32_t r, uint32_t sp);
uint32_t ms_rt_exception(Regs* R, uint32_t vec, uint32_t ret);
uint32_t ms_rt_irq(Regs* R, uint32_t level, uint32_t pc);
uint32_t ms_rt_idle(Regs* R, uint32_t pc);
uint32_t ms_rt_watchdog(Regs* R, uint32_t pc);
[[noreturn]] void ms_rt_yield(Regs* R, uint32_t target);
[[noreturn]] void ms_rt_fatal(const char* what, uint32_t value);
uint32_t ms_rt_try_fn(Regs* R, void (*fn)(void*), void* ctx);
#define ms_rt_r8 board_r8
#define ms_rt_r16 board_r16
#define ms_rt_w8 board_w8
#define ms_rt_w16 board_w16
#define ms_rt_w16_graphics board_w16_graphics
#endif

uint32_t rb(Regs* R, uint32_t a);
uint32_t rw(Regs* R, uint32_t a);
uint32_t rl(Regs* R, uint32_t a);
void wb(Regs* R, uint32_t a, uint32_t v);
void ww(Regs* R, uint32_t a, uint32_t v);
void wl(Regs* R, uint32_t a, uint32_t v);
// Provenance is attached only at the LSPC data port. RAM and other devices
// retain the ordinary access path, including its original byte ordering.
inline void ww_graphics(Regs* R,uint32_t a,uint32_t v,uint32_t writer,uint32_t owner) {
    a&=0xfffffeu;
    if((a&0xfe000eu)==0x3c0002u){
        if(writer>=0x05b52eu&&writer<0x05c000u&&R->graphics_group)owner=R->graphics_group;
        MS_VIA(w16_graphics)(a,v&65535u,writer,owner);
    }
    else ww(R,a,v);
}
inline void wl_graphics(Regs* R,uint32_t a,uint32_t v,uint32_t writer,uint32_t owner) {
    a&=0xfffffeu;
    if((a&0xfe0000u)!=0x3c0000u){wl(R,a,v);return;}
    ww_graphics(R,a,v>>16,writer,owner);ww_graphics(R,(a+2)&0xffffffu,v&65535u,writer,owner);
}

// ---- стек 68000 в ОЗУ: адреса возврата, сохранённые регистры ----
void push4(Regs* R, uint32_t v);
void push2(Regs* R, uint32_t v);
uint32_t pop4(Regs* R);
uint32_t pop2(Regs* R);

// ---- регистр состояния ----
inline uint32_t getsr(Regs* R, uint32_t x, uint32_t n, uint32_t z, uint32_t v, uint32_t c) {
    return R->S << 13 | R->IPL << 8 | x << 4 | n << 3 | z << 2 | v << 1 | c;
}
inline uint32_t gsr(Regs* R) { return getsr(R, R->X, R->N, R->Z, R->V, R->C); }
inline void set_ccr(uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s) {
    x = s >> 4 & 1; n = s >> 3 & 1; z = s >> 2 & 1; v = s >> 1 & 1; c = s & 1;
}
void set_sr(Regs* R, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s);
void set_sr_g(Regs* R, uint32_t s);
uint32_t get_usp(Regs* R);
void set_usp(Regs* R, uint32_t v);
uint32_t rte(Regs* R);

// ---- вызовы и переходы по адресу (приложение) ----
inline uint32_t CALL(Regs* R, uint32_t t) { return MS_VIA(call)(R, t); }
inline uint32_t settle(Regs* R, uint32_t r, uint32_t n, uint32_t sp) { return MS_VIA(settle)(R, r, n, sp, nullptr); }
inline uint32_t settle(Regs* R, uint32_t r, uint32_t n, uint32_t sp, const Set& loc) { return MS_VIA(settle)(R, r, n, sp, &loc); }
inline uint32_t jumps(Regs* R, uint32_t r, uint32_t sp) { return MS_VIA(jumps)(R, r, sp); }
inline uint32_t exception(Regs* R, uint32_t vec, uint32_t ret) { return MS_VIA(exception)(R, vec, ret); }
inline uint32_t irq(Regs* R, uint32_t level, uint32_t pc) { return MS_VIA(irq)(R, level, pc); }
inline uint32_t idle(Regs* R, uint32_t pc) { return MS_VIA(idle)(R, pc); }
inline uint32_t watchdog(Regs* R, uint32_t pc) { return MS_VIA(watchdog)(R, pc); }

// Досрочный возврат функции задачи в планировщик (Python: raise Yield).
[[noreturn]] inline void ms_yield(Regs* R, uint32_t target) { MS_VIA(yield)(R, target); MS_UNREACHABLE; }
[[noreturn]] inline void ms_fatal(const char* what, uint32_t value) { MS_VIA(fatal)(what, value); MS_UNREACHABLE; }
// Тело f выполняется под ловушкой: ms_yield внутри возвращает сюда адрес.
template <class F> uint32_t ms_try(Regs* R, F f) {
    return MS_VIA(try_fn)(R, [](void* c) { (*static_cast<F*>(c))(); }, &f);
}

// ---- арифметика с флагами (без общего состояния) ----
inline uint32_t asr32(uint32_t d, uint32_t k) { return uint32_t(int32_t(d) >> k); }
void addx(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
          uint32_t s, uint32_t d, uint32_t bits, uint32_t xi, uint32_t zi);
void subx(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
          uint32_t s, uint32_t d, uint32_t bits, uint32_t xi, uint32_t zi);
#define MS_SHIFT(name) void name(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, \
                                 uint32_t d, uint32_t k, uint32_t bits, uint32_t xi = 0);
MS_SHIFT(sh_lsl) MS_SHIFT(sh_lsr) MS_SHIFT(sh_asr) MS_SHIFT(sh_asl) MS_SHIFT(sh_roxl) MS_SHIFT(sh_roxr)
#undef MS_SHIFT
void sh_rol(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t d, uint32_t k, uint32_t bits);
void sh_ror(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t d, uint32_t k, uint32_t bits);
void divu(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d,
          uint32_t ni, uint32_t zi, uint32_t ci);
void divs(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d,
          uint32_t ni, uint32_t zi, uint32_t ci);
void chk(Regs* R, uint32_t bound, uint32_t v, uint32_t nxt);
void abcd(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d, uint32_t xi, uint32_t zi);
void sbcd(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d, uint32_t xi, uint32_t zi);
void nbcd(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t d, uint32_t xi, uint32_t zi);

}  // namespace ms
