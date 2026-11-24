// SPDX-License-Identifier: MIT
#pragma once
#include "hq_assets.h"
#include "hq_geometry.h"
namespace mslug {
// HQ geometry is assembled on a texture miss. SLOT1 retains its immutable
// textures and object programs, translates them, and scales the active viewport.
class FtHqVideo : public FtVideo {
public:
    bool start(VideoIo io,VideoAssets assets,AssetReader reader,uint32_t hq_offset,uint32_t hq_bytes);
    bool frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels=0);
    unsigned hq_decodes() const{return hq_.decodes();}
    bool asset_step(){return hq_.worker_step();}
    unsigned atlas_reads() const{return hq_.atlas_reads();}
    unsigned atlas_bytes() const{return hq_.atlas_bytes();}
    unsigned programs() const{return program_count_;}
    void palette_cache(bool enabled){pair_enabled_=enabled;}
    void backdrop_clear(bool enabled){clear_backdrop_=enabled;}
    void palette_format(unsigned format){palette_format_=format==15?15:16;}
private:
    HqAssets hq_;
    bool clear_backdrop_=true;
    alignas(4) uint8_t pixels_[18432]{};
    struct Mix {uint32_t palette=0,color=0;uint16_t pair=0;} mixes_[512];
    unsigned stride_=0,layout_format_=0,palette_format_=16;
    unsigned phase_x_=~0u;
    uint16_t component_[MS_PLAN_STRIPS]{};
    uint16_t program_component_[MS_PLAN_STRIPS]{};
    uint8_t kind_[MS_PLAN_STRIPS]{};
    VideoPart parts_[MS_PLAN_STRIPS+3]{};
    unsigned part_count_=0,program_count_=0;
    struct PairMeta {uint32_t key[6]{},token[2]{},used=0;uint16_t count=0,next=65535,pairs[256]{};};
    static_assert(sizeof(PairMeta)==552,"Pair dictionary size changed");
    PairMeta pair_meta_[128]{};
    uint16_t pair_heads_[256]{};
    uint32_t pair_epoch_=0,pair_token_[2]{},negative_keys_[32][6]{};
    unsigned negative_at_=0;
    bool pair_enabled_=true;
    uint32_t color(const MsVideoPlan& plan,unsigned palette,uint16_t pair);
    void vertex_hq(int x,int y);
    static uint16_t argb4444(uint32_t color);
    unsigned pack_palette(unsigned count,unsigned format);
    void pixel_layout(unsigned stride,unsigned format);
    bool draw(const FtTextureCache::Texture& texture,unsigned width,unsigned height,int x,int y);
    bool put(const void* key,unsigned key_bytes,unsigned width,unsigned height,unsigned stride,int x,int y,unsigned format=16);
    bool sprite_hq(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height,bool allow_pairs=true);
    bool fix_hq(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height);
    bool backdrop_hq(const MsVideoPlan& plan);
    bool object_program(unsigned start,int x_q4,int y_q4);
    bool build_frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels);
    bool pair_shape(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height,uint32_t* key,unsigned& palette);
    PairMeta* pair_find(const uint32_t* key);
    PairMeta* pair_store(const uint32_t* key);
    void pair_candidate(const uint32_t* key,unsigned palette);
    bool pair_cached(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height);
    bool pair_draw(const MsVideoPlan& plan,PairMeta& meta,FtTextureCache::Texture texture,unsigned palette,unsigned width,unsigned height,int x,int y);
    bool pair_put(const MsVideoPlan& plan,const uint32_t* key,unsigned palette,unsigned width,unsigned height,unsigned stride,int x,int y);
};
}
