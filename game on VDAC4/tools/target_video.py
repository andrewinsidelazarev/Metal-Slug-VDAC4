"""Capture the reference LSPC raster as immutable hardware-texture plans."""
from prepare_roms import ROOT
from target_runtime import replace_once


DEFER=r"""
/* ---- отложенное построение видимых строк ----
 * Строки 0..223 строятся одним проходом, когда 68000 дошёл до последней из
 * них. Записи в VRAM, палитру и выбор банков, сделанные между запросами
 * строк, пишутся в журнал (старое и новое значение). Перед проходом журнал
 * откатывается к началу кадра, затем каждая запись применяется перед той же
 * строкой, что и при построчном исполнении: вызовы ms_plan_* и пиксели те же.
 * Код 68000 и код видео больше не сменяют друг друга на каждой строке. */
static int s_tab_dirty, s_in_flush; /* таблица спрайтов (определена ниже) */
/* Профиль построения плана на ESP: такты отката журнала, спрайтов, FIX. */
uint32_t ms_video_prof[4];
static inline uint32_t vclock(void) {
#ifdef __XTENSA__
    uint32_t c; __asm__ volatile("rsr %0, ccount" : "=a"(c)); return c;
#else
    return 0;
#endif
}
enum { MS_VLOG_CAP = 4096, MS_VLOG_VRAM = 0, MS_VLOG_PAL = 1, MS_VLOG_BANK = 2, MS_VLOG_FIX = 3 };
typedef struct { uint8_t kind, bank; uint16_t index, oldv, newv; uint16_t tag; uint32_t serial; } MsVlog;
static MsVlog s_vlog[MS_VLOG_CAP];
static unsigned s_vlog_n, s_req, s_base;
static int s_defer, s_defer_checked;
static uint32_t *s_rows[NG_SCREEN_H];
uint32_t ms_plan_palette_serial(unsigned bank, unsigned index);
void ms_plan_palette_serial_set(unsigned bank, unsigned index, uint32_t serial);
/* Стенд: MS_VIDEO_NO_COLUMNS — всегда построчно (для сравнения). */
static int getenv_no_columns(void) {
#ifndef NG_TARGET
    static int checked, off;
    if (!checked) { checked = 1; off = getenv("MS_VIDEO_NO_COLUMNS") != NULL; }
    return off;
#else
    return 0;
#endif
}
static int defer_enabled(void) {
#ifndef NG_TARGET
    if (!s_defer_checked) { s_defer_checked = 1; s_defer = getenv("MS_VIDEO_NO_DEFER") == NULL; }
    return s_defer;
#else
    return 1;
#endif
}
static int s_logging;
static void render_line_now(int line, uint32_t *row);
static void render_frame_columns(void);
static void draw_fix(int scanline, uint32_t *row);
static void vlog_apply(const MsVlog *e, int redo) {
    uint16_t v = redo ? e->newv : e->oldv;
    switch (e->kind) {
    case MS_VLOG_VRAM: lspc_vram[e->index] = v; if (e->index >= 0x8000 && e->index < 0x8600) s_tab_dirty = 1; break;
    case MS_VLOG_PAL:
        if (redo) ms_plan_palette_changed(e->bank, e->index, e->oldv, e->newv);
        else ms_plan_palette_serial_set(e->bank, e->index, e->serial);
        s_palram[e->bank][e->index] = v; s_pens[e->bank][e->index] = color_to_argb(v); break;
    case MS_VLOG_BANK: s_pal_bank = v; break;
    case MS_VLOG_FIX: s_fix_use_bios = v; break;
    }
}
/* Строит строки s_base..s_req-1 и снова применяет весь журнал. */
static void vlog_flush(void) {
    uint32_t c0 = vclock();
    for (unsigned i = s_vlog_n; i-- > 0;) vlog_apply(&s_vlog[i], 0);
    ms_video_prof[0] += vclock() - c0;
    unsigned e = 0;
    s_tab_dirty = 1; s_in_flush = 1; /* VRAM вне видимых строк журнал не видит */
    int columns = s_base == 0 && s_req == NG_SCREEN_H && !getenv_no_columns();
    /* Посреди кадра допустимы изменения карт тайлов спрайтов (SCB1, < 0x7000:
     * применяются к своему спрайту в той же строке при проходе его столбца)
     * и слоя FIX (0x7000..0x7FFF, выбор BIOS): палитры и SCB2..4 — построчно. */
    for (unsigned i = 0; columns && i < s_vlog_n; ++i) {
        const MsVlog *v = &s_vlog[i];
        if (v->tag >= 1 && v->tag < NG_SCREEN_H &&
            !(v->kind == MS_VLOG_FIX || (v->kind == MS_VLOG_VRAM && v->index < 0x8600))) columns = 0;
    }
    if (columns) {
        while (e < s_vlog_n && s_vlog[e].tag == 0) vlog_apply(&s_vlog[e++], 1);
        uint32_t c1 = vclock();
        render_frame_columns();
        uint32_t c2 = vclock(); ms_video_prof[1] += c2 - c1;
        for (unsigned line = 0; line < NG_SCREEN_H; ++line) {
            while (e < s_vlog_n && s_vlog[e].tag <= line) vlog_apply(&s_vlog[e++], 1);
            draw_fix((int)line + NG_FIRST_VISIBLE, s_rows[line]);
#ifdef MS_SHADOW_PLAN
            ms_plan_verify_line(line,s_rows[line],s_spr,s_fix_cart,s_fix_bios);
#endif
        }
        ms_video_prof[2] += vclock() - c2;
    } else {
    uint32_t c3 = vclock();
    for (unsigned line = s_base; line < s_req; ++line) {
        while (e < s_vlog_n && s_vlog[e].tag <= line) vlog_apply(&s_vlog[e++], 1);
        render_line_now((int)line, s_rows[line]);
    }
    ms_video_prof[3] += vclock() - c3;
    }
    s_in_flush = 0;
    while (e < s_vlog_n) vlog_apply(&s_vlog[e++], 1);
    s_vlog_n = 0; s_base = s_req;
}
static MsVlog *vlog_entry(void) {
    if (s_vlog_n == MS_VLOG_CAP) vlog_flush();
    MsVlog *e = &s_vlog[s_vlog_n++]; e->tag = (uint16_t)s_req; return e;
}
void ms_video_log_vram(uint32_t index, uint16_t oldv, uint16_t newv) {
    ms_plan_source_changed(index,oldv,newv);
    if (!s_logging || oldv == newv) return;
    MsVlog *e = vlog_entry(); e->kind = MS_VLOG_VRAM; e->index = (uint16_t)index; e->oldv = oldv; e->newv = newv;
}
static void vlog_pal(int bank, uint32_t index, uint16_t oldv, uint16_t newv) {
    if (!s_logging) return;
    MsVlog *e = vlog_entry(); e->kind = MS_VLOG_PAL; e->bank = (uint8_t)bank; e->index = (uint16_t)index;
    e->oldv = oldv; e->newv = newv; e->serial = ms_plan_palette_serial(bank, index);
}
static void vlog_small(int kind, int oldv, int newv) {
    if (!s_logging || oldv == newv) return;
    MsVlog *e = vlog_entry(); e->kind = (uint8_t)kind; e->oldv = (uint16_t)oldv; e->newv = (uint16_t)newv;
}
void video_render_line(int line, uint32_t *row) {
    if (!defer_enabled()) { render_line_now(line, row); return; }
    if (line == 0) { s_vlog_n = 0; s_base = 0; s_logging = 1; }
    if (!s_logging || line < 0 || line >= NG_SCREEN_H) { render_line_now(line, row); return; }
    s_rows[line] = row; s_req = (unsigned)line + 1;
    if (line == NG_SCREEN_H - 1) { vlog_flush(); s_logging = 0; }
}
"""


COLUMNS=r'''
/* ---- кадр по столбцам ----
 * Если между видимыми строками не было записей в VRAM, палитру и банки
 * (журнал пуст внутри 1..223), строки отличаются только номером. Тогда план
 * строится по спрайтам: каждый спрайт сверху вниз по своим строкам, без
 * обхода всех спрайтов на каждой строке. Предел LSPC 96 спрайтов на строку
 * соблюдается счётчиком строки; порядок полос внутри спрайта тот же. */
static uint16_t s_col_count[NG_SCREEN_H]; /* до 381 спрайта на строку: 8 бит переполнялись */
/* Записи SCB1 посреди кадра по спрайтам: номера записей журнала по порядку. */
static int16_t s_wr_head[381], s_wr_tail[381], s_wr_next[4096];
static void column_sprite_lines(int n, const MsSprTab *s, int first, int last, const uint32_t *pens, int *cursor) {
    int x = s->x, y = s->y, rows = s->rows, zoom_x = s->zoom_x, zoom_y = s->zoom_y;
    int hidden = x >= 0x140 && x <= 0x1F0;
    /* Строки подряд копятся в буфер и уходят в план одним вызовом; атрибуты
     * тайла читаются один раз на тайл (16 строк без сжатия). */
    uint32_t run_rows[NG_SCREEN_H]; uint8_t run_numbers[NG_SCREEN_H];
    int run_start = -1, run_n = 0, last_tm = -1; uint16_t attr = 0; uint32_t code = 0;
    for (int line = first; line <= last + 1; line++) {
        /* Записи в карту тайлов этого спрайта, сделанные до этой строки. */
        while (line <= last && *cursor >= 0 && s_vlog[*cursor].tag <= (unsigned)line) {
            lspc_vram[s_vlog[*cursor].index] = s_vlog[*cursor].newv;
            *cursor = s_wr_next[*cursor]; last_tm = -1;
        }
        int skip = line > last || ++s_col_count[line] > 96 || hidden;
        if (skip) {
            if (run_n) ms_plan_sprite_rows((unsigned)run_start, (unsigned)run_n, (unsigned)n, (unsigned)x, (unsigned)(zoom_x + 1),
                                           run_rows, run_numbers, (unsigned)s_pal_bank, pens);
            run_n = 0;
            continue;
        }
        int scanline = line + NG_FIRST_VISIBLE;
        int sprite_line = (scanline - y) & 0x1FF;
        int zoom_line = sprite_line & 0xFF;
        int invert = sprite_line & 0x100;
        if (invert) zoom_line ^= 0xFF;
        if (rows > 0x20) {
            zoom_line %= (zoom_y + 1) << 1;
            if (zoom_line > zoom_y) {
                zoom_line = ((zoom_y + 1) << 1) - 1 - zoom_line;
                invert = !invert;
            }
        }
        int yt = s_zoom_rom[(zoom_y << 8) | zoom_line];
        int tile = yt >> 4, tile_row = yt & 0x0F;
        if (invert) { tile_row ^= 0x0F; tile ^= 0x1F; }
        uint32_t tm = (uint32_t)(n << 6) | (uint32_t)(tile << 1);
        if ((int)tm != last_tm) {
            last_tm = (int)tm;
            attr = lspc_vram[tm + 1];
            code = lspc_vram[tm] | (((uint32_t)attr << 12) & 0xF0000u);
            if (attr & 0x0008) code = (code & ~7u) | (lspc_anim_counter & 7);
            else if (attr & 0x0004) code = (code & ~3u) | (lspc_anim_counter & 3);
        }
        if (attr & 0x0002) tile_row ^= 0x0F;
        /* Те же поля, что ms_plan_sprite: тайл, строка тайла, отражения. */
        if (!run_n) run_start = line;
        run_rows[run_n] = (code & s_spr_tiles_mask & 0x1ffff) | ((uint32_t)tile_row << 17) | (((uint32_t)attr & 1u) << 21) | (((uint32_t)attr & 2u) << 21);
        run_numbers[run_n++] = (uint8_t)(attr >> 8);
#ifndef NG_TARGET
        uint32_t *row = s_rows[line];
        const uint8_t *gfx = s_spr + ((size_t)(code & s_spr_tiles_mask) << 8) + (tile_row << 4);
        const uint32_t *pal = pens + ((attr >> 8) << 4);
        const uint8_t *zx = s_zoom_x[zoom_x];
        int px = x;
        for (int i = 0; i < 16; i++) {
            if (!zx[i]) continue;
            int c = (attr & 1) ? gfx[15 - i] : gfx[i];
            if (c && px < NG_SCREEN_W) row[px] = pal[c];
            px = (px + 1) & 0x1FF;
        }
#endif
    }
}
static int16_t s_cursor[381];
/* Спрайты таблицы на строках [seg_first, seg_last] видимого окна. */
static void columns_segment(int seg_first, int seg_last, const uint32_t *pens) {
    int lo = NG_FIRST_VISIBLE;
    for (unsigned k = 0; k < s_act_n; k++) {
        int n = s_act[k];
        const MsSprTab *s = &s_tab[n];
        int cursor = s_cursor[n];
        /* Строки как в on_line(): [y, max_y] или с переносом [0,max_y] + [y,0x1FF];
         * для цепочки полос строки идут по возрастанию. */
        int r = s->rows > 0x20 ? 0x20 : s->rows, y = s->y, max_y = (y + r * 16 - 1) & 0x1FF;
        int f = seg_first + lo, l = seg_last + lo;
        if (max_y >= y) {
            int a = y > f ? y : f, b = max_y < l ? max_y : l;
            if (a <= b) column_sprite_lines(n, s, a - lo, b - lo, pens, &cursor);
        } else {
            int b = max_y < l ? max_y : l;
            if (f <= b) column_sprite_lines(n, s, f - lo, b - lo, pens, &cursor);
            int a = y > f ? y : f;
            if (a <= l) column_sprite_lines(n, s, a - lo, l - lo, pens, &cursor);
        }
        s_cursor[n] = (int16_t)cursor;
    }
}
/* Кадр по столбцам. Записи SCB2..4 посреди кадра делят его на отрезки строк:
 * в начале отрезка они применяются и таблица строится заново. Записи SCB1
 * применяются к своему спрайту в той же строке. В конце все применённые
 * записи откатываются (oldv в обратном порядке): журнал FIX-прохода затем
 * повторяет их все по порядку, как при построчном исполнении. */
static void render_frame_columns(void) {
#ifdef MS_SHADOW_PLAN
    ms_plan_begin(ms_shadow_plan());
#endif
    const uint32_t *pens = s_pens[s_pal_bank];
    uint32_t backdrop = pens[0xFFF];
    for (int line = 0; line < NG_SCREEN_H; line++) {
        ms_plan_backdrop(line, backdrop);
#ifndef NG_TARGET
        for (int i = 0; i < NG_SCREEN_W; i++) s_rows[line][i] = backdrop;
#endif
    }
    memset(s_col_count, 0, sizeof s_col_count);
    memset(s_wr_head, 255, sizeof s_wr_head);
    for (unsigned i = 0; i < s_vlog_n; i++) {
        const MsVlog *v = &s_vlog[i];
        if (v->kind != MS_VLOG_VRAM || v->index >= 0x7000 || v->tag < 1 || v->tag >= NG_SCREEN_H) continue;
        int sp = v->index >> 6;
        if (sp >= 381) continue;
        s_wr_next[i] = -1;
        if (s_wr_head[sp] < 0) s_wr_head[sp] = (int16_t)i; else s_wr_next[s_wr_tail[sp]] = (int16_t)i;
        s_wr_tail[sp] = (int16_t)i;
    }
    memcpy(s_cursor, s_wr_head, sizeof s_cursor);
    unsigned scb = 0; /* следующая запись журнала, проверяемая на SCB2..4 */
    int seg_first = 0;
    while (seg_first < NG_SCREEN_H) {
        /* Записи SCB2..4, сделанные до строки seg_first, и конец отрезка. */
        int seg_last = NG_SCREEN_H - 1;
        for (; scb < s_vlog_n; scb++) {
            const MsVlog *v = &s_vlog[scb];
            if (v->kind != MS_VLOG_VRAM || v->index < 0x8000 || v->index >= 0x8600 || v->tag < 1 || v->tag >= NG_SCREEN_H) continue;
            if ((int)v->tag > seg_first) { seg_last = (int)v->tag - 1; break; }
            lspc_vram[v->index] = v->newv; s_tab_dirty = 1;
        }
        if (s_tab_dirty || seg_first == 0) sprite_table();
        columns_segment(seg_first, seg_last, pens);
        seg_first = seg_last + 1;
    }
    /* Откат применённого: SCB1 и SCB2..4 к состоянию начала кадра. */
    for (unsigned i = s_vlog_n; i-- > 0;) {
        const MsVlog *v = &s_vlog[i];
        if (v->kind == MS_VLOG_VRAM && v->tag >= 1 && v->tag < NG_SCREEN_H &&
            (v->index < 0x7000 || (v->index >= 0x8000 && v->index < 0x8600))) lspc_vram[v->index] = v->oldv;
    }
    s_tab_dirty = 1;
    /* FIX рисуется построчно в vlog_flush: там же применяются его записи. */
}
'''


def defer_visible_lines(video):
    video=replace_once(video,'void video_render_line(int line, uint32_t *row) {','static void render_line_now(int line, uint32_t *row) {')
    video=replace_once(video,'    ms_plan_palette_changed(s_pal_bank,i,s_palram[s_pal_bank][i],v);',
        '    vlog_pal(s_pal_bank,i,s_palram[s_pal_bank][i],v);\n    ms_plan_palette_changed(s_pal_bank,i,s_palram[s_pal_bank][i],v);')
    video=replace_once(video,'void pal_select_bank(int bank) { s_pal_bank = bank & 1; }',
        'void pal_select_bank(int bank) { vlog_small(MS_VLOG_BANK, s_pal_bank, bank & 1); s_pal_bank = bank & 1; }')
    video=replace_once(video,'void video_set_fix_bios(int bios) { s_fix_use_bios = bios; }',
        'void video_set_fix_bios(int bios) { vlog_small(MS_VLOG_FIX, s_fix_use_bios, bios); s_fix_use_bios = bios; }')
    # Журнал и обёртка нужны раньше pal_write: вставляем после таблиц палитры.
    at=video.index('/* ---- palette ---- */')
    end=video.index('\n',video.index('static uint32_t color_to_argb'))
    body=video[video.index('static uint32_t color_to_argb'):video.index('uint16_t pal_read')]
    video=video[:at]+'/* ---- palette ---- */\n\n'+body+DEFER+'\n'+video[video.index('uint16_t pal_read'):]
    return video


def main():
    video=(ROOT/'third_party/metalslug/neogeorecomp/src/video.c').read_text(encoding='utf-8')
    video=replace_once(video,'#include "ng_internal.h"','#include "ng_internal.h"\n#include "video_plan.h"')
    video=replace_once(video,'    s_palram[s_pal_bank][i] = v;',
        '    ms_plan_palette_changed(s_pal_bank,i,s_palram[s_pal_bank][i],v);\n    s_palram[s_pal_bank][i] = v;')
    video=replace_once(video,'    int x = 0, y = 0, rows = 0, zoom_y = 0, zoom_x = 0, drawn = 0;',
        '    int x = 0, y = 0, rows = 0, zoom_y = 0, zoom_x = 0, drawn = 0, root = 0;')
    video=replace_once(video,'        if (rows == 0 || !on_line(scanline, y, rows)) continue;',
        '        if (!(ctl & 0x40)) root=n;\n        ms_plan_component(n,root);\n        if (rows == 0 || !on_line(scanline, y, rows)) continue;')
    start='    decode_sprites(crom, crom_size);'
    video=replace_once(video,start,'''#ifdef NG_TARGET
    s_spr_tiles_mask=0x1ffff;s_fix_cart_tiles=4096;
    memcpy(s_zoom_rom,zoom_rom,sizeof s_zoom_rom);
    for(int b=0;b<2;++b) for(int i=0;i<4096;++i) s_pens[b][i]=color_to_argb(0);
    return 0;
#else
''' + start)
    video=replace_once(video,'    return 0;\n}\n\nvoid video_set_fix_bios', '    return 0;\n#endif\n}\n\nvoid video_set_fix_bios')
    begin='        const uint8_t *gfx = s_spr + ((size_t)(code & s_spr_tiles_mask) << 8) + (tile_row << 4);'
    end='            px = (px + 1) & 0x1FF;\n        }'
    video=replace_once(video,begin,'''        ms_plan_sprite(scanline-NG_FIRST_VISIBLE,n,x,zoom_x+1,code&s_spr_tiles_mask,
                       tile_row,attr&3,s_pal_bank,attr>>8,pens);
#ifndef NG_TARGET
''' + begin)
    video=replace_once(video,end,end+'\n#endif')
    video=replace_once(video,'static void draw_fix(int scanline, uint32_t *row) {',
        '''static void draw_fix(int scanline, uint32_t *row) {
    ms_plan_fix(scanline-NG_FIRST_VISIBLE,s_fix_use_bios,s_pal_bank,s_pens[s_pal_bank],lspc_vram);
#ifndef NG_TARGET''')
    video=replace_once(video,'void video_render_line(int line, uint32_t *row) {',
        '''void video_render_line(int line, uint32_t *row) {
#ifdef MS_SHADOW_PLAN
    if(!line) ms_plan_begin(ms_shadow_plan());
#endif''')
    # Close the host-only FIX pixel loop before the function's closing brace.
    video=replace_once(video,'            if (px[i]) row[col * 8 + i] = pal[px[i]];\n    }\n}',
        '            if (px[i]) row[col * 8 + i] = pal[px[i]];\n    }\n#endif\n}')
    video=replace_once(video,'    for (int i = 0; i < NG_SCREEN_W; i++) row[i] = backdrop;',
        '    ms_plan_backdrop(line,backdrop);\n#ifndef NG_TARGET\n    for (int i = 0; i < NG_SCREEN_W; i++) row[i] = backdrop;\n#endif')
    video=replace_once(video,'    draw_fix(scanline, row);','''    draw_fix(scanline, row);
#ifdef MS_SHADOW_PLAN
    ms_plan_verify_line(line,row,s_spr,s_fix_cart,s_fix_bios);
#endif''')
    video=replace_once(video,'''    int x = 0, y = 0, rows = 0, zoom_y = 0, zoom_x = 0, drawn = 0, root = 0;

    for (int n = 0; n < 381; n++) {
        uint16_t ctl = lspc_vram[0x8200 + n];
        uint16_t zoom = lspc_vram[0x8000 + n];
        if (ctl & 0x40) {
            x = (x + zoom_x + 1) & 0x1FF;
            zoom_x = (zoom >> 8) & 0x0F;
        } else {
            y = 0x200 - (ctl >> 7);
            x = lspc_vram[0x8400 + n] >> 7;
            zoom_y = zoom & 0xFF;
            zoom_x = (zoom >> 8) & 0x0F;
            rows = ctl & 0x3F;
        }
        if (!(ctl & 0x40)) root=n;
        ms_plan_component(n,root);
        if (rows == 0 || !on_line(scanline, y, rows)) continue;
        if (++drawn > 96) break;''','''    int drawn = 0;
    /* Таблица спрайтов (x, y, высота, масштаб) строится один раз и заново —
     * только после записи в SCB2..SCB4 (VRAM 0x8000..0x85FF). Строка обходит
     * лишь спрайты с ненулевой высотой, в том же порядке, что и LSPC. */
    if (s_tab_dirty || !s_in_flush) sprite_table();
    for (unsigned k = 0; k < s_act_n; k++) {
        int n = s_act[k];
        const MsSprTab *s = &s_tab[n];
        int x = s->x, y = s->y, rows = s->rows, zoom_x = s->zoom_x, zoom_y = s->zoom_y;
        if (!on_line(scanline, y, rows)) continue;
        if (++drawn > 96) break;''')
    video=replace_once(video,'static int on_line(int scanline, int y, int rows) {','''
/* ---- таблица спрайтов кадра ---- */
typedef struct { int16_t x, y; uint8_t rows, zoom_x, zoom_y, pad; } MsSprTab;
static MsSprTab s_tab[381];
static uint16_t s_act[381];
static unsigned s_act_n;
static int s_tab_dirty = 1, s_in_flush;
/* Разбор цепочек SCB как в LSPC: x, y, высота и масштаб каждого спрайта. */
static void sprite_table(void) {
    int x = 0, y = 0, rows = 0, zoom_y = 0, zoom_x = 0, root = 0;
    s_act_n = 0;
    for (int n = 0; n < 381; n++) {
        uint16_t ctl = lspc_vram[0x8200 + n];
        uint16_t zoom = lspc_vram[0x8000 + n];
        if (ctl & 0x40) {
            x = (x + zoom_x + 1) & 0x1FF;
            zoom_x = (zoom >> 8) & 0x0F;
        } else {
            y = 0x200 - (ctl >> 7);
            x = lspc_vram[0x8400 + n] >> 7;
            zoom_y = zoom & 0xFF;
            zoom_x = (zoom >> 8) & 0x0F;
            rows = ctl & 0x3F;
            root = n;
        }
        ms_plan_component(n,root);
        s_tab[n].x = (int16_t)x; s_tab[n].y = (int16_t)y; s_tab[n].rows = (uint8_t)rows;
        s_tab[n].zoom_x = (uint8_t)zoom_x; s_tab[n].zoom_y = (uint8_t)zoom_y;
        if (rows) s_act[s_act_n++] = (uint16_t)n;
    }
    s_tab_dirty = 0;
}
static int on_line(int scanline, int y, int rows) {''')
    video=video.rstrip()+'\n'+COLUMNS
    video=defer_visible_lines(video)
    video+='''
/* Read-only state, consumed by the logic task once per immutable scene. */
const uint32_t* ms_video_object_colors(void){return s_pens[s_pal_bank];}
const uint8_t* ms_video_object_zoom(void){return s_zoom_rom;}
int ms_video_object_bios(void){return s_fix_use_bios;}
'''
    out=ROOT/'build/target_runtime';out.mkdir(exist_ok=True,parents=True)
    (out/'target_video.c').write_text(video,encoding='utf-8')


if __name__=='__main__':main()
