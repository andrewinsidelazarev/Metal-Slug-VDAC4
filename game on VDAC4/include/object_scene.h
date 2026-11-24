// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace mslug {
struct ObjectSprite {
    uint32_t key[4];
    uint8_t palettes[32];
    uint32_t tiles[32]; // full immutable SCB1 descriptors, including shrink samples beyond declared rows
    uint32_t context;
    uint32_t source_revision;
    int16_t x;
    uint16_t y,column,root;
    uint8_t rows,zoom_x,zoom_y,palette_count,kind,auto_animation;
};
struct ObjectScene {
    ObjectSprite sprites[381];
    uint32_t colors[4096];
    uint16_t fix[40*28];
    uint16_t count;
    uint8_t bios_font,animation;
};
// Owned by the logic thread alongside one reusable snapshot. The renderer
// only sees the immutable ObjectScene that the logic thread publishes.
struct ObjectSceneReuse {
    const ObjectScene* destination=nullptr;
    const uint32_t* sources=nullptr;
    const uint32_t* palette_bank=nullptr;
    uint32_t palette_versions[64]{};
};
// One logic-side encoder; completed scenes are immutable for the GPU worker.
// Only changed source maps are hashed. Coordinates/shrink/palette colours
// never generate a new image or a new graphics-resource key.
class ObjectSceneEncoder {
public:
    bool capture(ObjectScene& scene,const uint16_t* vram,const uint32_t* writers,
                 const uint32_t* contexts,const uint32_t* colors,bool bios_font,uint8_t animation,
                 const uint32_t* source_serials=nullptr,ObjectSceneReuse* reuse=nullptr,
                 const uint32_t* palette_versions=nullptr);
    unsigned source_hashes()const{return hashes_;}
    unsigned error_column()const{return error_column_;}
private:
    struct Cached {uint32_t key[4];uint8_t palettes[32];uint32_t serial;uint8_t rows,kind,count;bool valid;};
    Cached cache_[381]{};
    unsigned hashes_=0,error_column_=381;
};
}
