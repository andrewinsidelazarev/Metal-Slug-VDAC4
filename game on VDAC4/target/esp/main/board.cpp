// SPDX-License-Identifier: MIT
// Плата VDAC4 вокруг C++-кода игры (cpp/ms_board.h): ОЗУ, ПЗУ, LSPC, палитра,
// ввод-вывод и звук — устройства target_runtime (те же, что были у эмулятора),
// но без процессора: код игры зовёт их напрямую. Один в один с платой ПК
// (cpp/host/board.cpp) там, где это видно игре.
#include "port.h"
#include "ms_rt.h"
#include "ms_board.h"
#include <cstring>
extern "C" {
#include "ng_internal.h"
#include <neogeorecomp/bus.h>
extern uint16_t lspc_vram[0x10000];
extern uint8_t lspc_anim_counter;
uint8_t ms_prom_read8(uint32_t index);
void ms_lspc_write_graphics(uint32_t,uint16_t,uint32_t,uint32_t);
uint32_t bus_prom_index(uint32_t a);
}
const uint8_t* ms_prom_line(uint32_t index);   // game.cpp: 8 байтов ПЗУ, если они уже в памяти
void ms_prom_touch(const uint8_t* line);       // game.cpp: страница строки использована

std::atomic<int> ms_sound_level[2]{8, 8};

namespace ms {

Inputs inputs;
uint32_t frame;
void (*on_frame)();

namespace {
// Звук идёт отдельно (Z80 и готовые записи), но ожидание ответа Z80 в коде
// игры должно двигать его время: как на ПК, по 4 отсчёта 55555 Гц за чтение,
// не дальше конца текущего кадра.
constexpr int64_t REPLY_STEP = 4 * 216;
int64_t frame_base;
uint32_t vline;                         // счётчик строк LSPC: растёт с каждым чтением, как на ПК

void reply_poll(uint32_t a) {
    if ((a & 0xFE0001) == 0x320000 && ng_cycles < frame_base + NG_CLOCKS_PER_FRAME) ng_cycles += REPLY_STEP;
}
bool lspc_line(uint32_t a) { return (a & 0xFE0000) == 0x3C0000 && (a & 6) == 6; }
uint32_t line_counter() {
    vline = (vline + 1) % NG_LINES_PER_FRAME;
    uint32_t v = vline + 0x100;
    if (v >= 0x200) v -= NG_LINES_PER_FRAME;
    return (v << 7 | (lspc_anim_counter & 7)) & 0xFFFF;
}

// Строки ПЗУ, которые система закрывает пробелами (подсказки BIOS)
struct Patch { uint32_t at, len; };
Patch patches[8];
unsigned npatch;
uint32_t patch_lo = 0xFFFFFFFF, patch_hi;

// ---- кэш строк ПЗУ (ms_rt.h: RomLine) ----
// Чтение ПЗУ программы шло через 6–7 вложенных вызовов (dev_r16, prom_index, ms_prom_read16,
// PagedRom::read16, ms_rom_blank…) — около 600 раз за кадр логики. Строка, прочитанная обычным
// путём, попадает в кэш, и следующие чтения модули кода берут из него сами. Кэш сбрасывается
// при вытеснении страницы, смене банка и закрытии строк ПЗУ системой; раз в кадр страницы его
// строк отмечаются использованными (board_rom_age), чтобы очередь вытеснения PagedRom их видела.
RomLine* rom_lines;
#ifdef MS_ROM_LINES_CHECK
unsigned rom_hits, rom_mismatches;
#endif
const uint8_t* rom_fill(uint32_t a) {
    if (!rom_lines) return nullptr;
    const uint32_t line = a & ~7u;
    if (line - 0x2f30u < 65536u) return nullptr;         // таблицу RGB board_r16 считает сам
    const uint32_t index = bus_prom_index(line);
    if (index == 0xFFFFFFFFu || bus_prom_index(line + 7) != index + 7) return nullptr;
    if (index + 8 > patch_lo && index < patch_hi) return nullptr; // строки, закрытые системой
    const uint8_t* p = ms_prom_line(index);
    if (p) rom_lines[rom_slot(line)] = {line >> 3, p};
    return p;
}
const uint8_t* rom_hit(uint32_t a) {
    if (!rom_lines) return nullptr;
    const RomLine& line = rom_lines[rom_slot(a)];
    return line.tag == a >> 3 ? line.data : nullptr;
}
}  // namespace

void board_rom_lines(RomLine* lines) { rom_lines = lines; board_rom_flush(); }
// Промах кэша в модуле: строка, если она уже в памяти (в кэш она тоже попадает), иначе nullptr —
// тогда модуль читает обычным путём, и строка придёт в кэш после него.
const uint8_t* board_rom_line(uint32_t a) {
#ifdef MS_ROM_LINES_CHECK
    (void)a; return nullptr;
#else
    return rom_fill(a);
#endif
}
void board_rom_flush() {
    if (rom_lines) for (unsigned i = 0; i < ROM_LINES; ++i) rom_lines[i].tag = NONE;
}
// Раз в кадр: страницы, из которых модули читали мимо PagedRom, — «использованы», чтобы очередь
// вытеснения их не выбрала (сбрасывать кэш каждый кадр дороже: строки снова шли длинным путём).
void board_rom_age() {
    if (rom_lines) for (unsigned i = 0; i < ROM_LINES; ++i) if (rom_lines[i].tag != NONE) ms_prom_touch(rom_lines[i].data);
}

uint32_t board_r8(uint32_t a) {
    if (const uint8_t* p = ng_rmap[a >> 16]) return p[a & 0xFFFF];
    const uint8_t* line = rom_hit(a);
#ifndef MS_ROM_LINES_CHECK
    if (line) return line[a & 7];
#else
    const uint32_t fast = line ? line[a & 7] : 0;   // до обычного чтения: оно может вытеснить страницу
#endif
    if (lspc_line(a)) { uint32_t w = line_counter(); return (a & 1) ? (w & 0xFF) : (w >> 8); }
    reply_poll(a);
    const uint32_t v = ng_r8_slow(a);
#ifdef MS_ROM_LINES_CHECK
    if (line) { ++rom_hits; if (fast != v && rom_mismatches++ < 8) ms_core->log("MS ROMLINE r8 %06X %02X!=%02X", unsigned(a), unsigned(fast), unsigned(v)); }
#endif
    rom_fill(a);
    return v;
}
uint32_t board_r16(uint32_t a) {
    // All 32768 words of this P1 table are the same RGB555 bit permutation.
    const uint32_t offset=a-0x2f30u;
    if(offset<65536u&&!(offset&1u)&&ms_sections[MS_PROM].crc==0x3aba33bcu){
        const unsigned rgb=offset>>1;
        return ((rgb&1)<<12)|((rgb&30)>>1)|((rgb&32)<<8)|
               ((rgb&960)>>2)|((rgb&1024)<<4)|((rgb&30720)>>3);
    }
    if (const uint8_t* p = ng_rmap[a >> 16]) { p += a & 0xFFFF; return uint32_t(p[0]) << 8 | p[1]; }
    const uint8_t* line = rom_hit(a);
#ifndef MS_ROM_LINES_CHECK
    if (line) { line += a & 6; return uint32_t(line[0]) << 8 | line[1]; }
#else
    const uint32_t fast = line ? uint32_t(line[a & 6]) << 8 | line[(a & 6) + 1] : 0;
#endif
    if (lspc_line(a)) return line_counter();
    reply_poll(a);
    const uint32_t v = ng_r16_slow(a);
#ifdef MS_ROM_LINES_CHECK
    if (line) { ++rom_hits; if (fast != v && rom_mismatches++ < 8) ms_core->log("MS ROMLINE r16 %06X %04X!=%04X", unsigned(a), unsigned(fast), unsigned(v)); }
#endif
    rom_fill(a);
    return v;
}
void board_w8(uint32_t a, uint32_t v) {
    if (uint8_t* p = ng_wmap[a >> 16]) { p[a & 0xFFFF] = uint8_t(v); return; }
    ng_w8_slow(a, uint8_t(v));
}
void board_w16(uint32_t a, uint32_t v) {
    if (uint8_t* p = ng_wmap[a >> 16]) { p += a & 0xFFFF; p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); return; }
    ng_w16_slow(a, uint16_t(v));
}
void board_w16_graphics(uint32_t a,uint32_t v,uint32_t writer,uint32_t owner) {
    ms_lspc_write_graphics(a,uint16_t(v),writer,owner);
}

void board_vblank(Regs*) {
    lspc_vblank();                      // автоанимация; прерывания зовёт сам код игры
    ng_irq_pending = 0;
    ++frame;
    vline = 0;
    frame_base += NG_CLOCKS_PER_FRAME;
    if (ng_cycles < frame_base) ng_cycles = frame_base;
    ng_frame_start = frame_base;
    board_rom_age();
#ifdef MS_ROM_LINES_CHECK
    if (frame % 600 == 0) ms_core->log("MS ROMLINE check hits=%u mismatches=%u", rom_hits, rom_mismatches);
#endif
    if (on_frame) on_frame();
}

void board_watchdog(uint32_t pc) {
    static uint32_t seen[16]; static unsigned n;
    for (unsigned i = 0; i < n; ++i) if (seen[i] == pc) return;
    if (n < 16) seen[n++] = pc;
    ms_core->log("MS WAIT loop %06X without frame mark", unsigned(pc));
}

void board_init() {
    frame = 0; frame_base = ng_cycles; vline = 0;
    npatch = 0; patch_lo = 0xFFFFFFFF; patch_hi = 0;
    board_rom_flush();
}

void board_boot() {
    bus_select_bios_vectors(0);
    video_set_fix_bios(0);
    audio_select_bios_rom(0);
}

uint16_t* board_vram() { return lspc_vram; }
uint8_t* board_ram() { return bus_wram(); }

void board_patch_rom(uint32_t offset, const char* text, unsigned len) {
    for (unsigned i = 0; i < len; ++i) if (ms_prom_read8(offset + i) != uint8_t(text[i])) return;
    for (unsigned i = 0; i < npatch; ++i) if (patches[i].at == offset) return;
    if (npatch == sizeof patches / sizeof patches[0]) return;
    patches[npatch++] = {offset, len};
    if (offset < patch_lo) patch_lo = offset;
    if (offset + len > patch_hi) patch_hi = offset + len;
    board_rom_flush();
}

int sound_volume(int which) { return ms_sound_level[which & 1].load(std::memory_order_relaxed); }
void sound_set_volume(int which, int level) {
    ms_sound_level[which & 1].store(level < 0 ? 0 : level > VOL_LEVELS ? VOL_LEVELS : level, std::memory_order_relaxed);
}

}  // namespace ms

// Чтение ПЗУ с закрытыми строками (game.cpp: ms_prom_read8/16)
bool ms_rom_blank(uint32_t index) {
    using namespace ms;
    if (index < patch_lo || index >= patch_hi) return false;
    for (unsigned i = 0; i < npatch; ++i)
        if (index - patches[i].at < patches[i].len) return true;
    return false;
}
// Смена банка ПЗУ ($2FFFF0) или его сброс (target_bus.c, map_bank): строки кэша по старому банку
extern "C" void ms_prom_mapping_changed(void) { ms::board_rom_flush(); }
