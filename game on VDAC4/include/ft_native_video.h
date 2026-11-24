// SPDX-License-Identifier: MIT
#pragma once
#include "ft_video.h"
#include "native_graphics.h"
namespace mslug {
// Исходная графика Neo Geo 320x224 без HQ-каталога. Текстура полосы хранит
// только индексы (локальный слот палитры * 16 + перо) и не зависит от цветов.
// Палитры кадра собираются в одну область RAM_G и передаются одной записью,
// только если их содержимое изменилось. FT812 растягивает активное окно
// 304x224 на весь экран 1024x768.
class FtNativeVideo : public FtVideo {
public:
    static constexpr unsigned arena_bytes=32768,max_parts=1024;
    bool start(VideoIo io,VideoAssets assets,uint32_t c4,uint32_t fix_cart,uint32_t fix_bios);
    bool frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels=0);
    bool catalog(AssetReader reader,uint32_t base,unsigned bytes){bool ok=catalog_.start(reader,io_,base,bytes);if(!ok)error_=catalog_.error();return ok;}
    unsigned catalog_forms()const{return catalog_.count();}
    unsigned catalog_index_bytes()const{return catalog_.index_bytes();}
    unsigned direct_bytes()const{return direct_bytes_;}
    unsigned programs()const{return program_count_;}
    void batch_blocks(unsigned blocks){batch_blocks_=blocks<16?16:blocks;}
    unsigned palette_upload() const{return palette_upload_;}
    unsigned misses() const{return miss_count_;}
    unsigned drawn_pixels() const{return drawn_pixels_;}
    // Такты по фазам последнего кадра: сбор, загрузка, палитры, перекрытия, список.
    uint32_t phase[10]{}; // 8: сборка текстур (без передачи в FT), 9: разрезка/границы текстур
    unsigned oracle_now_=0,oracle_ideal_=0; // стенд: точки строк полос сейчас и при обрезке до незакрытого
    uint32_t (*clock)()=nullptr;
    void culling(bool enabled){culling_=enabled;}
    // Глобальная сетка выборки: одна на весь экран, чтобы соседние полосы
    // стыковались без щелей и наложений.
    static int edge_x(int x){int n=256*(x-8)-38;return n>=0?(n+75)/76:-((-n)/76);}
    static int edge_y(int y){int n=256*y-37;return 2+(n>=0?(n+74)/75:-((-n)/75));}
    static int phase_x(int x){return 76*edge_x(x)+38-256*(x-8);}
    static int phase_y(int y){return 75*(edge_y(y)-2)+37-256*y;}
private:
    struct Part;
    NativeGraphics catalog_;unsigned direct_bytes_=0;
    VideoPart scene_[max_parts+3]{};unsigned scene_count_=0,program_count_=0,current_program_=0;
    bool object_program(unsigned first,int x,int y);
    bool acquire_texture(const uint32_t* key,Part& part);
    struct Part {
        FtTextureCache::Texture texture;
        uint16_t strip,palette;      // palette: номер 64-байтовой ячейки области палитр
        int16_t x;
        uint8_t y,top,height,width,fix,missing;
        uint8_t columns;          // столбцов цепочки в одной текстуре (1 — обычная полоса)
        uint16_t group;           // начало списка полос столбцов в group_strips_
        uint32_t catalog_offset;
        uint16_t program;
        uint8_t visible_top,visible_bottom; // строки, не закрытые непрозрачными слоями сверху
        uint8_t band_top[3],band_bottom[3]; // то же для каждой полосы рисования
        uint8_t visible_left,visible_right,band_left[3],band_right[3];
    };
    Part parts_[max_parts]{};
    uint16_t missing_[max_parts]{};
    // Фоны и составные спрайты: соседние столбцы одной цепочки LSPC (полная
    // ширина, вплотную, одинаковая нарезка по высоте) рисуются одним битмапом.
    static constexpr unsigned max_columns=8;
    unsigned group_limit_=4; // 4 столбца: почти весь выигрыш FT при умеренном росте чтения с карты
public:
    void group_limit(unsigned n){group_limit_=n<1?1:n>max_columns?max_columns:n;}
private:
    uint16_t group_strips_[max_parts*2]{};
    unsigned group_used_=0;
    alignas(4) uint8_t wide_[max_columns*16*64]{};
    bool add_group(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns);
    void group_frame(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns,unsigned& top,unsigned& height) const;
    unsigned group_slots(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns,unsigned top,unsigned height,uint16_t* list,uint8_t (*row_slot)[64]) const;
    void group_key(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns,unsigned top,unsigned height,uint8_t (*row_slot)[64],uint32_t* key) const;
    bool add_chain(const MsVideoPlan& plan,unsigned first,unsigned last,int dir);
    bool culling_=true;
    unsigned part_count_=0,miss_count_=0,batch_blocks_=64,palette_upload_=0;
    // Логическая область палитр: место набора цветов постоянно, пока он жив.
    // Три физические копии (по одной на банк RAM_G) догоняют её по мере
    // очереди; shadow_ хранит то, что уже записано в каждый банк.
    static constexpr unsigned cells=arena_bytes/64;
    alignas(4) uint8_t arena_[arena_bytes]{};
    // Что уже записано в каждый банк: 64-битная сумма ячейки вместо её копии.
    uint64_t shadow_[3][cells]{};
    uint8_t shadow_valid_[3][cells]{};
    static uint64_t cell_sum(const uint8_t* cell);
    struct Blob {uint32_t hash=0,used=0;uint16_t cell=0,count=0,next=65535;} blobs_[cells];
    uint16_t blob_heads_[256]{},cell_owner_[cells]{};
    uint32_t palette_frame_=0;
    void palette_reset();
    void palette_erase(unsigned blob);
    int palette_allocate(unsigned count);
    bool palette_sync();
    uint8_t palette_bright_[MS_PLAN_PALETTES]{};
    // Набор из одной палитры снимка: ячейка области палитр в этом кадре.
    uint16_t single_cell_[MS_PLAN_PALETTES]{};
    uint32_t single_frame_[MS_PLAN_PALETTES]{};
    uint16_t fix_ids_[16]{},fix_cell_=0;uint32_t fix_frame_=0;bool fix_bright_=false;
    // Слой FIX прошлого кадра: если строки снимка те же, разбиение и ключи прежние.
    const MsVideoPlan* fix_plan_=nullptr;uint32_t fix_serial_=0;bool fix_plan_chain_=false;
    bool fix_prev_valid_=false,fix_recording_=false;
    struct FixPart {uint16_t x,top,width,height;uint32_t key[6];};
    FixPart fix_parts_[64]{};
    // Кэш частей по блокам FIX 128x64 (4 ряда x 3 столбца).
    struct FixBlock {FixPart parts[8];unsigned count=0;bool valid=false;};
    FixBlock fix_blocks_[12]{};
    FixBlock* fix_block_rec_=nullptr;
    unsigned fix_part_count_=0;
    bool add_fix_part(const MsVideoPlan& plan,const FixPart& cached);
    uint32_t last_block_=~0u;const uint8_t* last_view_=nullptr;
    unsigned stride_=0;
    uint32_t cover_[224][10]{};
    unsigned drawn_pixels_=0;
    void occlusion();
    bool build_frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels);
    unsigned sprite_slots(const MsSpriteStrip& strip,unsigned top,unsigned height,uint16_t* list,uint8_t* row_slot) const;
    bool add_sprite(const MsVideoPlan& plan,unsigned strip,unsigned top,unsigned height);
    bool add_fix(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height);
    bool blob(const MsVideoPlan& plan,const uint16_t* list,unsigned count,uint16_t& offset,bool& bright);
    bool request_part(AssetFrame frame,const Part& part,unsigned& blocks,bool& busy);
    bool want(AssetFrame frame,uint32_t address,unsigned& blocks,bool& busy);
    const uint8_t* bytes_at(AssetFrame& frame,uint32_t address,bool streaming);
    bool build_part(AssetFrame& frame,Part& part,bool streaming=false);
    bool load_missing();
    void draw_part(const Part& part);
    void draw_box(const Part& part,unsigned crop_left,unsigned crop_right,unsigned row_top,unsigned row_bottom);
public:
    static unsigned band_penalty; // такты за лишнюю полосу (стенд подбирает через MS_GPU_BAND)
private:
    static void opaque_rect(const uint8_t* ra,const uint8_t* rb,unsigned height,uint8_t* rect);
    static void split_bands(const uint8_t* lo,const uint8_t* hi,unsigned height,uint8_t* band);
    void backdrop_bands(const MsVideoPlan& plan);
    void sprite_key_native(const MsSpriteStrip& strip,unsigned top,unsigned height,const uint8_t* row_slot,uint32_t* key) const;
    void fix_key_native(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height,uint32_t* key) const;
};
}
