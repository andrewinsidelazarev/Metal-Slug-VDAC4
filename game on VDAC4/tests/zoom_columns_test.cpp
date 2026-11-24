// SPDX-License-Identifier: MIT
#include "zoom_columns.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Zoom column line %d: %s\n",__LINE__,#x);std::abort();}}while(0)

int main(){
    std::array<uint8_t,65536> zoom{};
    for(unsigned z=0;z<256;++z)for(unsigned line=0;line<256;++line)
        zoom[z*256+line]=uint8_t(3*line+z);
    using namespace mslug;
    const unsigned lines[]={0,22,23,45,46,255,256,511};
    const unsigned samples[]={22,88,423,489,22,429,82,489};
    for(unsigned i=0;i<8;++i)
        CHECK(zoom_column_sample(lines[i],63,22,zoom.data())==samples[i]);

    ObjectSprite sprite{};
    sprite.rows=1;sprite.zoom_x=1;sprite.zoom_y=22;sprite.column=72;sprite.source_revision=1;
    for(unsigned n=0;n<32;++n){
        const uint32_t attr=((31+n%2)<<8)|((n+1)&3)|(n%2?0x18:4);
        sprite.tiles[n]=(attr<<16)|(0x12e0+n*3);
    }
    ZoomColumnKeys keys;ZoomColumnRecipe recipe{};
    const uint32_t expected[]={0x95693c72,0x52f058cc,0x78d21373,0x241cd209};
    auto exact=[&](){return std::memcmp(expected,recipe.key,sizeof expected)==0;};
    CHECK(keys.make(sprite,6,zoom.data(),recipe)&&exact());
    CHECK(recipe.count==2&&recipe.palettes[0]==32&&recipe.palettes[1]==31);
    sprite.x=101;sprite.y=479;
    CHECK(keys.make(sprite,6,zoom.data(),recipe)&&exact());
    CHECK(keys.make(sprite,7,zoom.data(),recipe)&&!exact());
    CHECK(keys.make(sprite,6,zoom.data(),recipe)&&exact());

    for(auto& tile:sprite.tiles)tile+=21u<<24;
    ++sprite.source_revision;
    CHECK(keys.make(sprite,6,zoom.data(),recipe)&&exact());
    CHECK(recipe.palettes[0]==53&&recipe.palettes[1]==52);
    sprite.tiles[20]^=42;++sprite.source_revision;
    CHECK(keys.make(sprite,6,zoom.data(),recipe)&&exact());
    sprite.tiles[4]^=0x40;++sprite.source_revision;
    CHECK(keys.make(sprite,6,zoom.data(),recipe)&&!exact());

    auto second_zoom=zoom;second_zoom[22*256]=0xd7;
    ZoomColumnRecipe updated{};
    CHECK(keys.make(sprite,6,second_zoom.data(),updated));
    CHECK(std::memcmp(updated.key,recipe.key,sizeof recipe.key)!=0);
    sprite.rows=32;sprite.zoom_y=255;++sprite.source_revision;
    for(unsigned n=0;n<32;++n)sprite.tiles[n]=uint32_t(n)<<24;
    CHECK(!keys.make(sprite,0,zoom.data(),recipe)&&!recipe.count);
    std::puts("P8 zoom recipe: Python MD5 parity, sampled tail, palette remap, animations and cache lifetime passed");
}
