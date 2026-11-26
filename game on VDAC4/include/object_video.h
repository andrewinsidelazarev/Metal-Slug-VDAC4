// SPDX-License-Identifier: MIT
#pragma once
#include "object_assets.h"
#include "strip_index.h"
#include "object_scene.h"
#include "object_hq.h"
#include "ft_commands.h"
#include "zoom_catalog.h"
#include "zoom_columns.h"
namespace mslug {
enum class ObjectReady { ready,pending,failed,capacity };
struct ObjectVideoIo {
    void* context;
    // These callbacks resolve/request prepared RAM_G resources. They must not
    // decode images or read a catalogue. pending leaves the front DL intact.
    ObjectReady (*source)(void*,uint32_t offset,unsigned bytes,uint32_t* ramg);
    bool (*palette)(void*,const uint32_t* colors,unsigned count,uint32_t* ramg);
    unsigned palette_format=15; // PALETTED4444; 16 for exact RGB888 verification.
    const ZoomColumnCatalog* columns=nullptr;
    // Optional immutable little-endian 16-bit mask per source row. An
    // enabled caller guarantees full opacity iff the low nibble is nonzero.
    const uint8_t* (*opacity)(void*,uint32_t payload,unsigned stride,unsigned rows)=nullptr;
    // Visit the same visible bank dependencies without compiling GPU commands.
    bool dependencies_only=false;
    const ObjectHq* hq=nullptr;
    ObjectReady (*cold_material)(void*,uint32_t offset,const uint8_t** data)=nullptr;
    bool (*live_palette)(void*,const uint32_t* rgba,unsigned count,const uint32_t* native,
                         uint32_t record,unsigned from,uint32_t* ramg)=nullptr;
    // Native banks: a bank still loading but already placed in RAM_G (source() gave its address with
    // pending) is drawn from that address, so the list is built once. prepare() then returns pending
    // with built()==true; the caller shows the frame when the banks are in and calls loaded().
    bool build_while_loading=false;
    // Background strips (StripIndex): a background source (kind 0) whose strip is in the DAT draws its
    // parts from one RAM_G copy of the whole strip; hint() queues a strip just off screen ahead of use.
    const StripIndex* strips=nullptr;
    void (*hint)(void*,uint32_t file,unsigned bytes)=nullptr;
    // Заказ банков следующего снимка (dependencies_only): столбцы, у которых с последней полной подготовки
    // не изменилось ничего, что выбирает куски (ключ, y, высота, сжатие, фаза анимации, x или целиком на экране),
    // пропускаются — их банки уже заказаны. Касается только подсказок загрузчику, не списка кадра.
    bool skip_unchanged=false;
};
// Composes logical objects on SLOT1 using either the original indexed banks
// or the offline-filtered P8 atlas selected by the DAT header.
class ObjectVideo {
public:
    // Источник спрайта по его столбцу (кэш column_sources_; только поток отрисовки).
    const ObjectAssets::Source* column_source(const ObjectSprite&,const ObjectAssets&);
    ObjectReady prepare(const ObjectScene&,const ObjectAssets&,const uint8_t* zoom,
                        ObjectVideoIo io,uint32_t hud_surface);
    const ZoomColumnCatalog::Entry* find_column(const ObjectSprite&,unsigned phase,const uint8_t* zoom,
                                                 const ZoomColumnCatalog&,ZoomColumnRecipe&);
    const ObjectHq::Column* hq_column(const ObjectSprite& sprite,unsigned phase,const uint8_t* zoom,
                                     const ObjectHq& hq,ZoomColumnRecipe& recipe){
        return column_keys_.make(sprite,phase,zoom,recipe)?hq.find(recipe.key):nullptr;
    }
    // Caller retires the previous swap and pins all ready resources before draw.
    // Only RAM_DL and registers. The caller may run Evo RAM_G DMA in parallel.
    bool draw(FtCommands&);
    // The last prepare() returned pending only because banks are still loading: the list is complete.
    bool built()const{return pending_&&through_&&!blocked_;}
    // Every bank of the built frame has arrived: the list may be shown.
    void loaded(){if(built())pending_=false;}
    const uint32_t* hq_display_list(unsigned& bytes);
    unsigned spans()const{return count_;}
    unsigned culled()const{return culled_;}
    unsigned words()const{return words_;}
    unsigned program_words()const{return program_words_;}
    unsigned pixels()const{return pixels_;}
    unsigned universal_sources()const{return universal_;}
    // Диагностика: разные куски графики (части, колонки, тайлы), нужные последнему prepare(),
    // и их байты, округлённые до секторов 512 Б.
    unsigned diag_parts()const{return diag_parts_;}
    unsigned diag_bytes()const{return diag_bytes_;}
    static constexpr unsigned diag_slots=2048;
    const uint32_t* diag_keys()const{return diag_keys_;}     // смещение куска в файле + 1, 0 — пусто
    void diag_table(bool on){diag_table_=on;}   // record builds: keep the per-piece table (diag_keys/diag_sizes)
    const uint16_t* diag_sizes()const{return diag_sizes_;}   // его байты
    unsigned zoom_columns()const{return column_matches_;}
    const char* error()const{return error_;}
private:
    static constexpr unsigned span_capacity=1024;
    struct Span {
        struct Clip {uint8_t left,right,top,bottom;};
        uint32_t source,palette;
        uint32_t hq_cell,hq_material; // DAT cell address, then RAM_G address after visibility resolution
        uint16_t stride,x,y,width,height;
        union {int16_t solid[4];Clip split[2];};
        int8_t step;bool opaque,mirror;
        union {bool solid_cross;bool has_split;};
        union {uint8_t mask_x;uint8_t hq_tile_slot;};
        uint8_t hq_width,hq_height; // source window for a hardware-zoomed tile
        uint16_t hq_rows; // stored height of a prepared column strip
        uint8_t hq_edges;
        union {const uint8_t* mask_rows;Clip clip;};
        int texture_height()const{return hq_rows?hq_rows:stride==16?35:18;}
        int vertical_transform(unsigned output_height,int& origin)const;
    } spans_[span_capacity]{};
    struct PhaseRange {unsigned key;uint8_t low,high;};
    union {
        uint32_t cover_[224][10];
        struct {
            PhaseRange phases[64];
            uint16_t order[span_capacity],row_epoch[224];
            uint32_t sort_key[span_capacity];
        } hq_work_;
    };
    uint32_t palette_[256]{};
    ZoomColumnKeys column_keys_;
    struct Bank {uint32_t file,texture;unsigned bytes;ObjectReady ready;};
    static constexpr unsigned bank_slots=64;   // банков за кадр бывает 40-70: при 32 ячейках они вытесняли друг друга
    Bank banks_[bank_slots]{};
    // Источник по столбцу спрайта (0..380): тот же ключ в том же столбце от кадра к кадру — тот же источник.
    // Подряд по столбцам вместо поиска в общем кэше каталога и двоичного поиска по каталогу в PSRAM.
    struct ColumnSource {uint32_t key[4];const ObjectAssets::Source* source;const ObjectAssets* assets;unsigned generation;};
    ColumnSource column_sources_[381]{};
    // Столбцы последней полной подготовки (skip_unchanged); epoch — её номер, отпечаток — XOR слов ключа.
    struct SeenColumn {uint32_t epoch,fingerprint;int16_t x;uint16_t y;uint8_t rows,zoom_x,zoom_y,phase;};
    SeenColumn seen_[381]{};
    uint32_t seen_epoch_=0,seen_next_=0;
    struct PaletteRef {uint32_t at;unsigned count;uint8_t ids[16];};
    PaletteRef palette_refs_[16]{};
    int16_t rows_[224]{};
    struct RowRun {int16_t source;uint8_t top,height;int8_t step;};
    RowRun row_runs_[224]{};
    unsigned row_run_count_=0;
    uint32_t needed_rows_=0;
    uint16_t front_[224]{};
    // Compile before touching the FIFO. Leave room to diagnose a frame that
    // cannot fit in the hardware list without overflowing the work buffer.
    static constexpr unsigned dl_capacity=2048;
    alignas(4) uint32_t program_[3072]{};
    unsigned program_words_=0;
    struct HudRange {uint8_t left,right,row;};
    HudRange hud_ranges_[532]{};
    uint16_t hud_fix_[40*28]{};
    unsigned hud_range_count_=0;
    bool hud_valid_=false,hud_bios_=false;
    unsigned count_=0,culled_=0,words_=0,format_=15,pixels_=0,universal_=0,column_matches_=0;uint32_t background_=0;
    const char* error_="";
    bool pending_=false,over_capacity_=false,identity_zoom_=false,pressure_cull_=false;
    bool through_=false,blocked_=false;   // build_while_loading; a bank without a place in RAM_G yet
    static constexpr uint32_t no_address=0xffffffffu;
    uint32_t diag_keys_[2048]{};uint16_t diag_sizes_[2048]{};unsigned diag_parts_=0,diag_bytes_=0;
    // background: the sprite's SCB was written by the game's scroll-plane code (kind 0); bit 15 of the size.
    // The per-piece table (12 KB, cleared every pass and written at random) is kept only in a record build:
    // on the board it was about a fifth of the render's data-cache misses. Otherwise parts are only counted.
    bool diag_table_=false;
    void diag_use(uint32_t at,unsigned bytes,bool background){
        if(!diag_table_){++diag_parts_;diag_bytes_+=(bytes+511)&~511u;return;}
        unsigned i=(at*2654435761u)>>21;
        for(unsigned n=0;n<2048;++n,i=(i+1)&2047){
            if(diag_keys_[i]==at+1)return;
            if(!diag_keys_[i]){diag_keys_[i]=at+1;diag_sizes_[i]=uint16_t(bytes|(background?0x8000u:0u));++diag_parts_;diag_bytes_+=(bytes+511)&~511u;return;}
        }
    }
    bool unlimited_front_=false,row_cached_=false,row_visible_=false,row_extra_=false,runs_cached_=false;
    uint16_t row_y_=0;uint8_t row_rows_=0,row_zoom_=0;
    bool sprite(const ObjectSprite&,const ObjectScene&,const ObjectAssets&,const uint8_t*,ObjectVideoIo);
    bool zoomed_hq(const ObjectSprite&,const ObjectScene&,const uint8_t*,ObjectVideoIo);
    bool prepared_hq(const ObjectSprite&,ObjectVideoIo,const ObjectHq::Column&,const ZoomColumnRecipe&);
    bool rect(uint32_t source,unsigned stride,uint32_t palette,int x,int y,int width,int height,int step,
              const int* solid=nullptr,bool mirror=false,const uint8_t* mask_rows=nullptr,unsigned mask_x=0,bool solid_cross=false);
    ObjectReady bank(const ObjectAssets::Range&,ObjectVideoIo,uint32_t&);
    ObjectReady baked_palette(uint32_t offset,ObjectVideoIo,uint32_t& address);
    ObjectReady resolve_hq(const ObjectScene&,ObjectVideoIo);
    bool palettes(const ObjectScene&,const uint8_t*,unsigned,ObjectVideoIo,uint32_t&);
    void cull(bool trim_edges);
    void clip_hq();
    bool build(bool point_handles=false);
    void order_hq();
    bool build_hq(const ObjectScene&,ObjectVideoIo,bool ordered=false);
    struct FixPart {const FixObjects::Part* part;uint32_t bank;};
    FixPart fix_parts_[FixObjects::max_visible_parts]{};
    unsigned fix_count_=0;
    void match_fix(const ObjectScene&,const FixObjects&,uint64_t (&covered)[28]);
    unsigned hq_phase(unsigned phase,int step,unsigned length,uint32_t previous);
    uint32_t active_cell_=0,active_material_=0;
    bool fail(const char* text){error_=text;return false;}
    bool exceed(const char* text){over_capacity_=true;return fail(text);}
};
}
