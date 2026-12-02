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
// Банк кадра, взятый из кэша ObjectVideo без source(): смещение в файле, адрес в RAM_G и размер (ObjectVideoIo::touch).
struct BankUse {uint32_t file,ramg,bytes;};
// Сверка в эмуляторе (MS_VIDEO_VERIFY): прямоугольник списка перед cull() — что и откуда рисуется.
struct VerifySpan {uint32_t source,palette;uint16_t stride,x,y,width,height;int8_t step;bool mirror;};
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
    // Банки, готовые в прошлых кадрах, берутся из кэша без source() (каждый вызов — блокировка загрузчика).
    // После прохода по спрайтам touch() одной блокировкой отмечает их в кадре, как отметил бы source(), и
    // проверяет, что каждый на прежнем месте и загружен. false — prepare() повторяет кадр через source().
    bool (*touch)(void*,const BankUse* banks,unsigned count)=nullptr;
};
// Composes logical objects on SLOT1 from the original indexed banks (P8 pieces of the DAT).
// The offline-filtered HQ (xBRZ) atlas path was removed with its block in the DAT: io.hq must be null.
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
    unsigned joined()const{return joined_;}   // прямоугольников, дописанных к предыдущему (rect)
    // Прямоугольников со строками через одну и больше (сжатие по вертикали, clip_row_run) за кадр и
    // прямоугольников в одну точку источника (рисуются вершиной с CELL) в последнем build().
    unsigned progressions()const{return progressions_;}
    // Состав кадра (диагностика переполнения): прямоугольники экранного текста, столбцов каталога ZCOL,
    // сжатых спрайтов вне каталога, спрайтов без сжатия; спрайтов с прямоугольниками; прямоугольников до cull.
    const unsigned* origins()const{return origin_;}
    // Формы прямоугольников списка: точка источника, столбец в 1 точку, строка в 1 точку, остальные.
    void shapes(unsigned (&c)[4])const{c[0]=c[1]=c[2]=c[3]=0;
        for(unsigned n=0;n<count_;++n){const auto& s=spans_[n];++c[s.width==1?(s.height==1?0:1):s.height==1?2:3];}}
    unsigned points()const{return points_;}
    static constexpr unsigned max_spans=1536;
#ifdef MS_ZCOL_RECORD
    // Сборка-регистратор: видимый столбец со сжатием, которого нет в каталоге ZCOL (find_column).
    void (*zcol_miss)(const ObjectSprite&,unsigned phase,const ZoomColumnRecipe&)=nullptr;
#endif
#ifdef MS_VIDEO_VERIFY
    // Сверка: сюда prepare() копирует прямоугольники перед cull() (verify_count; verify_pressure — был ли
    // cull() раньше, при переполнении: тогда копия неполная).
    VerifySpan* verify_spans=nullptr;unsigned verify_count=0;bool verify_pressure=false;
#endif
    unsigned culled()const{return culled_;}
    unsigned words()const{return words_;}
    // Переполнение списка: слова первого прохода (без ручек точек) и номер прямоугольника, на котором список
    // перерос 2048 слов (иначе count_). Состав списка по видам команд: см. word_mix.
    unsigned first_pass_words()const{return first_pass_words_;}
    unsigned first_over_at()const{return first_over_at_;}
    const unsigned* first_mix()const{return first_mix_;}
    // Сверка (MS_VIDEO_VERIFY): тот же список прямоугольников заново — сжатой записью (фаза строк в
    // вершине) или прежней (BITMAP_TRANSFORM_F у каждого). Список полон (true), даже если перерос 2048 слов.
    bool rebuild(bool compact){
        const bool keep=compact_;compact_=compact;over_capacity_=false;error_="";
        const bool built=build(point_handles_);compact_=keep;
        return built||(over_capacity_&&program_words_<3072);
    }
    // src, vertex, palette, size, offset, layout, matrix, translate, handle, other
    void word_mix(unsigned (&mix)[10])const;
    unsigned program_words()const{return program_words_;}
    unsigned pixels()const{return pixels_;}
    const uint32_t* program_data(unsigned& n)const{n=program_words_;return program_;}   // сверка MS_VIDEO_VERIFY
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
    static constexpr unsigned span_capacity=max_spans;
    // Прямоугольник списка: 36 байт (без полей прежнего HQ-пути было 52). cull() и build() проходят весь массив
    // каждый кадр, и он не помещается в кэш данных вместе с остальным: меньше строк PSRAM на кадр.
    struct Span {
        uint32_t source,palette;
        const uint8_t* mask_rows;   // 16-битные маски непрозрачности по строкам источника (cull), или nullptr
        uint16_t stride,x,y,width,height;
        int16_t solid[4];           // непрозрачный прямоугольник (opaque)
        int8_t step;bool opaque,mirror;uint8_t mask_x;
    } spans_[span_capacity]{};
    static_assert(sizeof(Span)==36||sizeof(void*)==8,"Span layout");   // 36 B на ESP; на ПК (k27/dlsim) указатель 8 B
    uint32_t cover_[224][10];
    uint32_t palette_[256]{};
    ZoomColumnKeys column_keys_;
    struct Bank {uint32_t file,texture;unsigned bytes;ObjectReady ready;};
    static constexpr unsigned bank_slots=64;   // банков за кадр бывает 40-70: при 32 ячейках они вытесняли друг друга
    Bank banks_[bank_slots]{};
    // Готовые банки прошлых кадров по ячейке banks_ (только проходы с io.touch) и взятые из них за этот проход.
    struct KnownBank {uint32_t file,texture;unsigned bytes;};
    KnownBank known_[bank_slots]{};
    static constexpr unsigned touch_capacity=128;
    BankUse touched_[touch_capacity]{};
    unsigned touched_count_=0;
    bool touch_banks(const ObjectVideoIo& io){
        if(!touched_count_)return true;
        const bool fine=io.touch(io.context,touched_,touched_count_);
        touched_count_=0;
        return fine;
    }
    // Источник по столбцу спрайта (0..380): тот же ключ в том же столбце от кадра к кадру — тот же источник.
    // Подряд по столбцам вместо поиска в общем кэше каталога и двоичного поиска по каталогу в PSRAM.
    struct ColumnSource {uint32_t key[4];const ObjectAssets::Source* source;const ObjectAssets* assets;unsigned generation;};
    ColumnSource column_sources_[381]{};
    // Столбцы последней полной подготовки (skip_unchanged); epoch — её номер, отпечаток — XOR слов ключа.
    struct SeenColumn {uint32_t epoch,fingerprint;int16_t x;uint16_t y;uint8_t rows,zoom_x,zoom_y,phase;};
    SeenColumn seen_[381]{};
    uint32_t seen_epoch_=0,seen_next_=0;
    struct PaletteRef {uint32_t at;unsigned count;uint8_t ids[16];};
    // Палитры кадра по набору номеров: за кадр 70-150 вызовов, при 16 ячейках они вытесняли друг друга.
    static constexpr unsigned palette_ref_slots=64;
    PaletteRef palette_refs_[palette_ref_slots]{};
    // Маски непрозрачности кусков: таблица каталога неизменна, пока он открыт, а каждый поиск в ней —
    // двоичный по PSRAM (~14 шагов). Помним ответ между кадрами; другой io.opacity — кэш заново.
    struct OpacityHit {uint32_t payload;uint16_t stride,rows;const uint8_t* mask;};
    static constexpr unsigned opacity_slots=256;
    OpacityHit opacity_cache_[opacity_slots]{};
    const uint8_t* (*opacity_owner_)(void*,uint32_t,unsigned,unsigned)=nullptr;
    const uint8_t* opacity_rows(const ObjectVideoIo& io,uint32_t payload,unsigned stride,unsigned rows){
        if(opacity_owner_!=io.opacity){for(auto& hit:opacity_cache_)hit.payload=0;opacity_owner_=io.opacity;}
        auto& hit=opacity_cache_[(payload*2654435761u)>>24];
        if(hit.payload==payload&&payload&&hit.stride==stride&&hit.rows==rows)return hit.mask;
        const uint8_t* mask=io.opacity(io.context,payload,stride,rows);
        hit={payload,uint16_t(stride),uint16_t(rows),mask};
        return mask;
    }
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
    unsigned joined_=0,progressions_=0,points_=0,origin_[6]{};bool sprite_catalog_=false;
    unsigned over_at_=0,first_pass_words_=0,first_over_at_=0,first_mix_[10]{};
    bool compact_=true,point_handles_=false;   // фаза строк в вершине; ручки точек в последнем build()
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
    bool rect(uint32_t source,unsigned stride,uint32_t palette,int x,int y,int width,int height,int step,
              const int* solid=nullptr,bool mirror=false,const uint8_t* mask_rows=nullptr,unsigned mask_x=0);
    ObjectReady bank(const ObjectAssets::Range&,ObjectVideoIo,uint32_t&);
    bool palettes(const ObjectScene&,const uint8_t*,unsigned,ObjectVideoIo,uint32_t&);
    void cull(bool trim_edges);
    bool build(bool point_handles=false);
    bool fail(const char* text){error_=text;return false;}
    bool exceed(const char* text){over_capacity_=true;return fail(text);}
};
}
