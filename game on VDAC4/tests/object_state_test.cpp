// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
extern "C" {
#include "ng_internal.h"
#include "video_plan.h"
void ms_video_log_vram(uint32_t,uint16_t,uint16_t);
uint16_t reference_pal_read(uint32_t);
void reference_pal_write(uint32_t,uint16_t);
void reference_pal_select_bank(int);
const uint32_t* reference_colors(void);
}
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"FAIL %s:%u: %s\n",__FILE__,__LINE__,#x);std::exit(1);}}while(0)
int main(){
    static uint8_t lut[65536];
    for(unsigned i=0;i<sizeof lut;++i)lut[i]=uint8_t((i*151u)^(i>>8));
    CHECK(video_load(nullptr,0,nullptr,0,nullptr,lut)==0);
    CHECK(!std::memcmp(ms_video_object_zoom(),lut,sizeof lut));
    CHECK(ms_video_object_bios()==1);
    for(unsigned bank=0;bank<2;++bank){
        pal_select_bank(bank);reference_pal_select_bank(bank);
        // Every 16-bit DAC value, in both banks and through mirrored/odd
        // addresses. The reference routines are extracted without alteration
        // from the original neogeorecomp video.c by the test runner.
        for(unsigned v=0;v<65536;++v){
            uint32_t address=0x400000u|((v*131u)&0x1ffffu);
            unsigned i=(address>>1)&4095;
            pal_write(address,uint16_t(v));reference_pal_write(address,uint16_t(v));
            CHECK(pal_read(address)==reference_pal_read(address));
            CHECK(ms_video_object_colors()[i]==reference_colors()[i]);
            pal_write(address,uint16_t(v)); // unchanged writes keep the color
            CHECK(ms_video_object_colors()[i]==reference_colors()[i]);
        }
    }
    for(unsigned bank=0;bank<2;++bank){
        pal_select_bank(bank);reference_pal_select_bank(bank);
        CHECK(!std::memcmp(ms_video_object_colors(),reference_colors(),4096*4));
        for(unsigned i=0;i<4096;++i)CHECK(pal_read(i*2)==reference_pal_read(i*2));
    }
    video_set_fix_bios(0);CHECK(ms_video_object_bios()==0);
    for(unsigned sprite=0;sprite<381;++sprite){
        ms_plan_vram_origin(sprite,0x51e08+sprite,0x100000+sprite*12);
        ms_video_log_vram(sprite*64,0,1);
        ms_video_log_vram(sprite*64+63,1,2);
        ms_video_log_vram(sprite*64+3,7,7);
        CHECK(ms_plan_source_serials()[sprite]==2);
        CHECK(ms_plan_writers()[sprite]==0x51e08+sprite);
        CHECK(ms_plan_contexts()[sprite]==0x100000+sprite*12);
    }
    ms_plan_vram_origin(381,1,1);ms_video_log_vram(381*64,0,1);
    CHECK(ms_plan_source_serials()[380]==2);
    CHECK(video_load(nullptr,0,nullptr,0,nullptr,lut)==0);
    CHECK(ms_video_object_bios()==1);
    for(unsigned i=0;i<381;++i)CHECK(!ms_plan_writers()[i]&&!ms_plan_contexts()[i]&&!ms_plan_source_serials()[i]);
    for(unsigned b=0;b<2;++b){pal_select_bank(b);for(unsigned i=0;i<4096;++i)CHECK(pal_read(i*2)==0);}
    CHECK(video_load(nullptr,0,nullptr,0,nullptr,nullptr)==-1);
    std::puts("PASS logical graphics state: 131072 DAC writes match original video.c; banks, mirrors, zoom, provenance, reset");
}
