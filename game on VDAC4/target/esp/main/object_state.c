// SPDX-License-Identifier: MIT
// Logical graphics state only. No scanline renderer, decoded ROM textures or
// raster journal is linked into the device application.
#include "ng_internal.h"
#include "video_plan.h"
#include <string.h>

static uint16_t palettes[2][4096];
static uint32_t colors[2][4096];
static uint32_t palette_versions[2][64];
static uint8_t zoom[65536];
static int palette_bank, fix_bios = 1;
static uint32_t writers[381], contexts[381], source_serials[381];

static uint32_t color_to_argb(uint16_t w) {
    int dark = (w >> 15) & 1;
    int r = ((w >> 7) & 30) | ((w >> 14) & 1);
    int g = ((w >> 3) & 30) | ((w >> 13) & 1);
    int b = ((w << 1) & 30) | ((w >> 12) & 1);
    r = ((r << 1) | !dark) * 255 / 63;
    g = ((g << 1) | !dark) * 255 / 63;
    b = ((b << 1) | !dark) * 255 / 63;
    return 0xff000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
uint16_t pal_read(uint32_t address) { return palettes[palette_bank][(address >> 1) & 4095]; }
void pal_write(uint32_t address, uint16_t value) {
    unsigned i = (address >> 1) & 4095;
    if (palettes[palette_bank][i] == value) return;
    palettes[palette_bank][i] = value;
    colors[palette_bank][i] = color_to_argb(value);
    ++palette_versions[palette_bank][i/64];
}
void pal_select_bank(int bank) { palette_bank = bank & 1; }
void video_set_fix_bios(int bios) { fix_bios = bios; }
int video_load(const uint8_t* crom, size_t crom_size, const uint8_t* srom, size_t srom_size,
               const uint8_t* sfix, const uint8_t* zoom_rom) {
    (void)crom; (void)crom_size; (void)srom; (void)srom_size; (void)sfix;
    if (!zoom_rom) return -1;
    memcpy(zoom, zoom_rom, sizeof zoom);
    memset(palettes, 0, sizeof palettes);
    memset(palette_versions, 0, sizeof palette_versions);
    memset(writers, 0, sizeof writers); memset(contexts, 0, sizeof contexts);
    memset(source_serials, 0, sizeof source_serials);
    for (unsigned b = 0; b < 2; ++b)
        for (unsigned i = 0; i < 4096; ++i) colors[b][i] = color_to_argb(0);
    palette_bank = 0; fix_bios = 1;
    return 0;
}
void video_shutdown(void) {}
// LSPC guarantees index < 381*64. Ownership can change even when the
// stored word is identical, while the scene encoder's revision cannot.
void ms_plan_write_sprite_word(unsigned index,uint16_t before,uint16_t after,uint32_t pc,uint32_t context) {
    const unsigned sprite=index/64;
    writers[sprite]=pc;contexts[sprite]=context;
    if(before!=after)++source_serials[sprite];
}
void ms_plan_vram_origin(unsigned sprite, uint32_t pc, uint32_t context) {
    if (sprite < 381) { writers[sprite] = pc; contexts[sprite] = context; }
}
void ms_plan_source_changed(unsigned index, uint16_t before, uint16_t after) {
    if (index < 381 * 64 && before != after) ++source_serials[index / 64];
}
void ms_video_log_vram(uint32_t index, uint16_t before, uint16_t after) {
    ms_plan_source_changed(index, before, after);
}
const uint32_t* ms_plan_writers(void) { return writers; }
const uint32_t* ms_plan_contexts(void) { return contexts; }
const uint32_t* ms_plan_source_serials(void) { return source_serials; }
const uint32_t* ms_video_object_colors(void) { return colors[palette_bank]; }
const uint32_t* ms_video_palette_versions(void) { return palette_versions[palette_bank]; }
const uint8_t* ms_video_object_zoom(void) { return zoom; }
int ms_video_object_bios(void) { return fix_bios; }
