// SPDX-License-Identifier: MIT
// Palette anchors for offline HQ conversion, observed from the real ROM raster.
#include "video_plan.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
namespace {
struct Anchor {uint32_t score=0,colors[16]{};};
std::array<Anchor,0x20000> sprites;
std::array<Anchor,8192> fonts;
unsigned captured;
void take(Anchor& a,const uint32_t* colors) {
    unsigned unique=0,brightness=0;
    for(unsigned p=1;p<16;++p) {
        bool fresh=true;for(unsigned q=1;q<p;++q)if(colors[p]==colors[q])fresh=false;
        unique+=fresh;brightness+=((colors[p]>>16)&255)+((colors[p]>>8)&255)+(colors[p]&255);
    }
    uint32_t score=1+(unique<<16)+brightness;
    if(score>a.score){a.score=score;std::memcpy(a.colors,colors,64);}
}
void write(const char* name,const void* data,size_t bytes) {
    FILE* file=std::fopen(name,"wb");if(!file||std::fwrite(data,1,bytes,file)!=bytes)std::abort();std::fclose(file);
}
struct Save {~Save(){
    if(!captured)return;
    std::filesystem::create_directories("build/hq-catalog");
    write("build/hq-catalog/sprites.anchors",sprites.data(),sizeof sprites);
    write("build/hq-catalog/fonts.anchors",fonts.data(),sizeof fonts);
    unsigned c=0,f=0;for(const auto& a:sprites)c+=bool(a.score);for(const auto& a:fonts)f+=bool(a.score);
    std::printf("HQ palette anchors: %u frames, %u/131072 C4 cells, %u/8192 FIX cells\n",captured,c,f);
}} save;
}
extern "C" void ms_host_gpu(const uint32_t* fb) {
    if(!fb)return;
    const auto* plan=ms_shadow_plan();++captured;
    for(unsigned s=0;s<plan->strip_count;++s) {
        const auto& strip=plan->strips[s];unsigned last_tile=~0u,last_palette=~0u;
        for(unsigned y=0;y<strip.height;++y) {
            unsigned tile=strip.rows[y]&0x1ffff,palette=strip.row_palettes[y];
            if(tile!=last_tile||palette!=last_palette)take(sprites[tile],plan->palettes[palette]);
            last_tile=tile;last_palette=palette;
        }
    }
    for(unsigned y=0;y<224;y+=8)for(unsigned x=0;x<40;++x) {
        const auto& row=plan->fix[y];unsigned cell=row.cells[x];
        take(fonts[row.bios*4096+(cell&4095)],plan->palettes[row.palettes[cell>>12]]);
    }
}
