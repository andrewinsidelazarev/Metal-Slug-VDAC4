// SPDX-License-Identifier: MIT
#pragma once
#include "zm_app.h"
#include "file_channel.h"
#include "vdac4_asset_worker.h"
#include "controls.h"
#include "paged_rom.h"
#include "video_plan.h"
#include "object_scene.h"
#include "packed_bank_index.h"
#include "strip_index.h"
#include <atomic>
// Счётчик тактов процессора для разбивки времени кадра логики.
#if defined(__XTENSA__)
inline uint32_t ms_cycles(){uint32_t c;asm volatile("rsr %0, ccount":"=a"(c));return c;}
#else
uint32_t ms_cycles();
#endif
enum {MS_PROF_EXEC,MS_PROF_VIDEO,MS_PROF_TIMER,MS_PROF_AUDIO,MS_PROF_FRAME,MS_PROF_COUNT};
extern uint32_t ms_prof[MS_PROF_COUNT];
struct MsSection { uint32_t offset,bytes,crc; };
enum { MS_PROM,MS_BIOS,MS_FIXC,MS_FIXB,MS_ZOOM,MS_M1,MS_SM1,MS_C4,MS_ADPCM,MS_HQ,MS_AUDIO,MS_HOT,MS_HOTIDX,MS_PROMZ,MS_ZCOL,MS_SECTION_LIMIT };
extern const zm_core_t* ms_core;
extern std::atomic<bool> ms_running;
// Полные строки статистики раз в 2 минуты, в остальные окна — одна строка MS W (game.cpp).
extern std::atomic<bool> ms_log_verbose;
extern std::atomic<uint32_t> ms_frames;
// Position in the level, written by the logic every tick (game.cpp end_frame): BIOS user mode (bits 31..30),
// mission (29..27), camera X integer part from WRAM 0x6F50 (15..0). The level prefetch plan is keyed by it.
extern std::atomic<uint32_t> ms_level_position;
extern mslug::FileChannel ms_file;
extern mslug::Vdac4AssetWorker ms_assets;
extern MsSection ms_sections[MS_SECTION_LIMIT];
extern MsSection ms_pinned_prom;
extern unsigned ms_packed_bank_count;
extern uint32_t ms_hq_info_at,ms_hq_info_crc,ms_hq_texture_at;
struct MsHqLayout {
    uint32_t columns,parts,strip_bytes,hot_bytes,crc,cold_bytes,colors,variants,palette_bytes;
    uint32_t metadata_at,metadata_bytes,strip_at,palette_at,cold_at;
    uint32_t sprite_index_at,sprite_index_bytes,sprite_index_crc,sprite_pages,sprite_cells,sprite_banks,sprite_at;
    uint32_t fix_index_at,fix_index_bytes,fix_index_crc,fix_at,fix_banks;
    unsigned palette_page;
};
extern MsHqLayout ms_hq_layout;
uint32_t ms_crc32(const uint8_t*,unsigned,uint32_t previous=0);
extern std::atomic<uint32_t> ms_mixed_sfx_cycles;
bool ms_game_canvas();
struct MsAttackPlan {
    static constexpr unsigned block_limit=256,page_limit=block_limit/16;
    uint32_t offset=0,checksum[page_limit]{};
    uint16_t blocks[block_limit]{};
    unsigned count=0;
};
extern MsAttackPlan ms_attacks;
extern uint32_t ms_resident_sfx_bytes,ms_resident_sfx_crc;
bool ms_load_attack_page(unsigned page,uint8_t* destination);
bool ms_packed_bank(uint32_t file,mslug::PackedBank& bank);
// The dense packed index (its split banks load as 8 KiB), or nullptr.
const mslug::PackedBankIndex* ms_packed_index();
const mslug::StripIndex* ms_strip_index();   // background strips of the DAT, or nullptr
inline constexpr unsigned ms_boot_bank_limit=48;
extern uint32_t ms_boot_banks[ms_boot_bank_limit];
extern unsigned ms_boot_bank_count;
extern std::atomic<int> ms_sound_level[2]; // громкость музыки и эффектов 0..10 (экран OPTION)
extern unsigned ms_section_count;
void ms_error(const char* message);
void ms_service();
void* ms_alloc(unsigned bytes);
bool ms_cpp_open();
unsigned ms_cpp_used();
bool ms_module_open(unsigned index);
// Исполняемое внутреннее ОЗУ под MSCODE4 (прошивка 0.1.157+): звать в start, пока память цела.
// ZM_OK — место есть; иначе игра не стартует.
// nullptr — кусок под MSCODE4 наш; иначе текст ошибки для экрана
const char* ms_code_ram_reserve(const zm_core_t* core);
void ms_modules_close();
// ОЗУ 68000 и кэш строк ПЗУ во внутреннем ОЗУ ESP: занять в start сразу за code_ram, отдать после ms_logic_join.
void ms_wram_reserve();
void ms_wram_release();
// Кэш строк ПЗУ программы (ms_rt.h: RomLine; board.cpp заполняет и сбрасывает).
namespace ms { struct RomLine; void board_rom_lines(RomLine* lines); void board_rom_flush(); }
ms::RomLine* rom_lines_for_logic();   // game.cpp: кэш, который получат Regs::rom логики
bool ms_read(uint32_t offset,void* destination,unsigned bytes);
// usb_dat.cpp: MSLUG.DAT on the ESP's USB flash drive (optional, firmware 0.1.175+). ms_usb_open after the card's
// header is checked (from game_task, not from inside read_header): the copy is used only if its length and header
// are the same. data_read runs on the caller's stack: call these only from tasks with a 12 KiB+ stack. ms_usb_read: false when the
// drive is not in use, or the read failed — then the drive is switched off and the caller reads through the Z80.
bool ms_usb_open(uint32_t package_bytes);
bool ms_usb_active();
bool ms_usb_read(uint32_t offset,void* destination,unsigned bytes);
void ms_usb_disable(const char* why);
void ms_usb_close();
struct MsUsbStats {uint32_t reads,bytes,ms,longest_ms;};   // cumulative; longest_ms since the last call
MsUsbStats ms_usb_stats();
void ms_object_usb_stop();   // object_gpu.cpp: stop the USB graphics loader task (before ms_gpu_close)
bool ms_ft_write(uint32_t address,const void* data,unsigned bytes);
bool ms_wait_swap();
// Полоса загрузки: 368 делений (736 точек). Доли этапов — по их времени на
// плате (журнал 9FB12902): ELF-модули на Z80 0..291 (launcher/display.asm,
// FT_AT_LINKED), постоянные разделы DAT ~5 с, запуск ПЗУ (712 кадров) —
// почти весь остаток; титульный кадр короткий, после него полоса исчезает. Внутри этапа полоса идёт по реальному счётчику.
constexpr unsigned MS_LOAD_LINKED=291,MS_LOAD_SECTIONS_END=307,MS_LOAD_BOOT=308,MS_LOAD_GRAPHICS=366,MS_LOAD_FULL=368;
constexpr unsigned MS_BOOT_FRAMES=712; // кадров запуска ПЗУ до титульного экрана (QEMU: "MS BOOT frames=712")
bool ms_loading(unsigned units,const char* caption=nullptr);
mslug::Controls ms_input(bool playing);
int ms_logic_prepare();
void ms_logic_join();
void ms_core0_rest_audio();
void ms_core0_rest_assets();
bool ms_game();
extern "C" unsigned ms_sound_service_try(void);
void ms_set_playing();
bool ms_gpu_open();
bool ms_gpu_prepare();
bool ms_gpu_asset_step(void*);
void ms_trace_idle(char kind,uint32_t began_ms,uint32_t ms); // MS_LINK_TRACE: простой загрузчика, пока кадр ждёт банки
bool ms_bank_wait_urgent(); // отрисовка ждёт банки кадра: загрузчик не уступает ядро
bool ms_ft_attach();
bool ms_park_canvas();
bool ms_resume_canvas();
uint32_t ms_boot_pc();
bool ms_gpu_frame(const mslug::ObjectScene& scene,bool retry);
bool ms_gpu_presented();
void ms_render_wake();   // game.cpp: разбудить задачу отрисовки (пришёл банк графики)
bool ms_gpu_pending();
uint32_t ms_gpu_wait_cycles();
void ms_gpu_phases(uint32_t* out);
void ms_gpu_direct_stats(unsigned& bytes,unsigned& programs);
void ms_gpu_object_stats(unsigned& universal,unsigned& hud_bytes,unsigned& lookup_hits,unsigned& lookup_searches);
extern uint32_t ms_audio_prof[4]; // такты Z80, FLAC/микшера и число блоков
extern void (*ms_snapshot_done)();
void ms_gpu_stats(unsigned& uploaded,unsigned& copied,unsigned& hits,unsigned& decodes);
void ms_gpu_work(unsigned& tx_ms,unsigned& calls,unsigned& atlas_reads,unsigned& atlas_bytes,unsigned& objects);
bool ms_audio_parallel();
bool ms_audio_graphics_ready(unsigned minimum_ms=60);
bool ms_audio_prefetch_ready();
bool ms_audio_worker(void*);
void ms_audio_reserve();
void ms_audio_join();
bool ms_audio_open();
void ms_audio_prepare_effects();
bool ms_audio_enable();
void ms_audio_close();
void ms_gpu_close();
