// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MS_PLAN_STRIPS 512
#define MS_PLAN_PALETTES 384
#define MS_PLAN_NONE 65535
typedef struct {
    uint16_t next, palette;
    int16_t x;
    uint8_t y, width, height, reserved;
    uint32_t rows[64]; // tile[16:0], row[20:17], horizontal flip[21]
    uint16_t row_palettes[64]; // palette changes need not fragment one hardware strip
} MsSpriteStrip;
typedef struct {
    uint16_t cells[40], palettes[16];
    uint8_t bios, reserved;
} MsFixLine;
typedef struct {
    uint32_t palettes[MS_PLAN_PALETTES][16];
    MsSpriteStrip strips[MS_PLAN_STRIPS];
    MsFixLine fix[224];
    uint32_t backdrop[224];
    uint16_t first[381], last[381], palette_ids[512];
    uint16_t roots[381]; // LSPC chain roots, independent sprite/background objects
    uint32_t owners[381],writers[381]; // ROM object context and writer, not screen-position guesses
    uint32_t palette_serials[512];
    uint16_t strip_count, palette_count;
    uint8_t failed;
    /* Номер снимка в этом буфере и строки FIX, изменившиеся относительно
     * прошлого снимка в нём же (бит на строку): рендер не сравнивает 25 КБ. */
    uint32_t capture_serial;
    uint32_t fix_dirty[7];
} MsVideoPlan;
void ms_plan_begin(MsVideoPlan* plan);
void ms_plan_palette_changed(unsigned bank, unsigned index, uint16_t before, uint16_t after);
void ms_plan_sprite(unsigned line, unsigned sprite, unsigned x, unsigned width,
                    uint32_t tile, unsigned row, unsigned flip, unsigned bank,
                    unsigned palette, const uint32_t* pens);
void ms_plan_sprite_rows(unsigned line, unsigned count, unsigned sprite, unsigned x, unsigned width,
    const uint32_t* rows, const uint8_t* numbers, unsigned bank, const uint32_t* pens);
void ms_plan_fix(unsigned line, int bios, unsigned bank, const uint32_t* pens, const uint16_t* vram);
void ms_plan_backdrop(unsigned line, uint32_t color);
uint16_t ms_zoom_mask(unsigned width);
void ms_plan_metrics(uint32_t* frames, uint32_t* strips, uint32_t* palettes);
void ms_plan_component(unsigned sprite,unsigned root);
void ms_plan_vram_origin(unsigned sprite,uint32_t pc,uint32_t owner);
void ms_plan_origins_refresh(void); // logic owns the capture; after native scene updates
const uint32_t* ms_plan_writers(void);
const uint32_t* ms_plan_contexts(void);
const uint32_t* ms_plan_source_serials(void);
void ms_plan_source_changed(unsigned index,uint16_t before,uint16_t after);
const uint32_t* ms_video_object_colors(void);
const uint32_t* ms_video_palette_versions(void);
const uint8_t* ms_video_object_zoom(void);
int ms_video_object_bios(void);
MsVideoPlan* ms_shadow_plan(void);
void ms_plan_verify_line(unsigned line,const uint32_t* expected,const uint8_t* sprites,
                         const uint8_t* cart_fix,const uint8_t* bios_fix);
void ms_video_fault(const char* message);
#ifdef __cplusplus
}
#endif
