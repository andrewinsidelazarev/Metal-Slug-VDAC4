// Плата вокруг кода игры: то, что нужно системе (ms_system.cpp) сверх
// rb/rw/... из ms_rt.h. На ПК — host/board.cpp, на ESP32 — esp/board.cpp.
#pragma once
#include <cstdint>

namespace ms {

struct Inputs {                     // активная единица
    uint8_t p1, p2;                 // джойстик и кнопки: 1 вверх, 2 вниз, 4 влево, 8 вправо, $10 A ...
    uint8_t start1, start2, select1, select2, coin1, coin2, service, test;
};
extern Inputs inputs;
extern uint32_t frame;              // номер кадра (ожиданий кадра)

void board_init();                  // ПЗУ, память, звук
void board_boot();                  // как BIOS отдаёт плату игре: векторы и fix-слой картриджа, звук игры
uint16_t* board_vram();             // 64 К слов видеопамяти LSPC
uint8_t* board_ram();               // 64 КБ рабочего ОЗУ
void board_graphics_capture(const char* folder,uint32_t frame); // PC logical-scene export
void board_graphics_catalogue(const char* path); // PC whole-source resource catalogue
void board_patch_rom(uint32_t offset, const char* text, unsigned len);  // P ROM (с $000000 = второй МБ файла)

// звук: громкость музыки и эффектов 0..10 (экран OPTION)
enum { VOL_MUSIC = 0, VOL_SFX = 1, VOL_LEVELS = 10 };
int sound_volume(int which);
void sound_set_volume(int which, int level);

extern void (*on_frame)();          // после каждого кадра (ввод, вывод, сверка)

// система (ms_system.cpp)
struct Regs;
void system_run(Regs* R);           // не возвращается
void system_to_menu();              // Esc: игра заново, сразу главное меню START/OPTION

}  // namespace ms
