// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"
#include "video_plan.h"
#include "ft_texture_cache.h"
namespace mslug {
struct VideoAssets {
    void* context;
    AssetFrame (*begin)(void*);
    AssetStatus (*request)(void*,AssetFrame,uint32_t);
    AssetStatus (*status)(void*,AssetFrame);
    const uint8_t* (*view)(void*,AssetFrame,uint32_t);
    void (*release)(void*,AssetFrame);
};
struct VideoPart {
    uint32_t source=0;
    const uint32_t* data=nullptr;
    unsigned words=0;
    int x_q4=0,y_q4=0;
};
struct VideoRange {uint32_t offset,bytes;};
struct VideoIo {
    void* context;
    bool (*upload)(void*,uint32_t address,const void* data,unsigned bytes);
    bool (*wait_swap)(void*);
    bool (*present)(void*,const uint32_t* list,unsigned words);
    void (*pump)(void*); // yield to the independent I/O worker; host may advance its model
    void (*service)(void*);
    bool (*alive)(void*);
    void (*progress)(void*,unsigned ready,unsigned total);
    bool (*copy)(void*,uint32_t destination,uint32_t source,unsigned bytes)=nullptr;
    bool (*fence)(void*)=nullptr;
    void* (*allocate)(void*,unsigned)=nullptr;
    void (*deallocate)(void*,void*)=nullptr;
    bool (*present_scene)(void*,const VideoPart*,unsigned)=nullptr;
    void (*frame_begin)(void*)=nullptr;
    void (*resource)(void*,uint32_t,unsigned)=nullptr;
    void (*category)(void*,unsigned)=nullptr;
    void (*prefetch)(void*,const VideoRange*,unsigned)=nullptr;
    bool (*direct_graphics)(void*,uint32_t,uint32_t,unsigned)=nullptr;
    void (*snapshot_done)(void*)=nullptr; // снимок сцены renderer больше не читает
};
class FtVideo {
public:
    bool start(VideoIo io,VideoAssets assets,uint32_t c4,uint32_t fix_cart,uint32_t fix_bios);
    bool frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels=0);
    bool presented() const { return presented_; }
    const char* error() const { return error_; }
    unsigned words() const { return words_; }
    unsigned bytes() const { return cursor_; }
    unsigned bank() const { return bank_; }
    unsigned cache_hits() const {return cache_hits_;}
    unsigned copy_bytes() const {return copy_bytes_;}
protected:
    struct Colors {
        uint32_t rgba[256]{},keys[512]{};
        uint16_t slots[512]{};
        unsigned count=0;
        void reset();
        bool index(uint32_t color,uint8_t& out);
    } colors_;
    VideoIo io_{};
    VideoAssets assets_{};
    uint32_t c4_=0,fix_cart_=0,fix_bios_=0,cursor_=0;
    unsigned bank_=0,write_bank_=0,words_=0;
    unsigned minimum_bright_pixels_=0,bright_pixels_=0;
    FtTextureCache textures_;
    struct PaletteKey {uint32_t colors[16]{},hash=0,id=0,age=0;uint16_t next=65535;} palette_keys_[256];
    uint16_t palette_heads_[512]{};
    uint32_t palette_ids_[MS_PLAN_PALETTES]{},palette_clock_=0,palette_serial_=0;
    unsigned cache_hits_=0;
    unsigned copy_bytes_=0;
    const MsVideoPlan* plan_=nullptr;
    uint32_t backdrop_old_[3][224]{};
    bool backdrop_valid_[3]{};
    const char* error_="not initialized";
    bool ok_=false,presented_=false;
    uint32_t dl_[2048]{};
    uint32_t dl_state_[64]{};
    uint64_t dl_state_valid_=0;
    bool compact_dl_=false;
    uint16_t order_[MS_PLAN_STRIPS]{};
    alignas(4) uint8_t indices_[4096]{};
    uint8_t background_rows_[224]{};
    bool fail(const char* error);
    void emit(uint32_t word);
    void vertex(int x,int y);
    void layout(unsigned stride);
    void matrix(unsigned a,unsigned c,unsigned e,unsigned f);
    uint32_t upload(const void* data,unsigned bytes);
    bool wait(AssetFrame frame);
    bool block(AssetFrame frame,uint32_t address);
    const uint8_t* data(AssetFrame frame,uint32_t address);
    void release(AssetFrame& frame);
    bool request_strip(AssetFrame& frame,const MsSpriteStrip& strip);
    bool sprite(const MsVideoPlan& plan,const MsSpriteStrip& strip,AssetFrame frame,unsigned y,unsigned height);
    bool fix(const MsVideoPlan& plan,unsigned x,unsigned y,unsigned width,unsigned height);
    bool backdrop(const MsVideoPlan& plan);
    bool bitmap(unsigned width,unsigned height,int x,int y);
    uint32_t palette_key(const uint32_t* colors);
    unsigned sprite_key(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height,uint32_t* key,bool colors=true);
    unsigned fix_key(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned height,uint32_t* key,unsigned width=64);
    bool cached(const void* key,unsigned bytes,unsigned width,unsigned height,int x,int y);
    bool save_bitmap(const void* key,unsigned bytes,unsigned width,unsigned height,unsigned stride,int x,int y);
    bool draw_texture(const FtTextureCache::Texture& texture,unsigned width,unsigned height,int x,int y);
    bool ensure_texture(const void* key,unsigned bytes,FtTextureCache::Texture& texture);
};
}
