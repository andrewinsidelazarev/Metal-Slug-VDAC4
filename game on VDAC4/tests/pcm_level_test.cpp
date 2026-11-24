#include "zm_level.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
int main() {
    constexpr unsigned rate=55555,block=256;
    zm_level_t level{};zm_level_init(&level,rate,ZM_LEVEL_BASE_DB,ZM_LEVEL_MIN_DB);
    float pcm[block*2];float first=level.gain_db;
    for(unsigned at=0;at<rate*8;at+=block) {
        for(unsigned i=0;i<block;++i) {
            float x=0.03f*std::sin(float(at+i)*6.28318530718f*1000/rate);
            pcm[i*2]=x;pcm[i*2+1]=x*0.5f;
        }
        zm_level_process(&level,pcm,block);
        for(unsigned i=0;i<block;++i) {
            assert(std::isfinite(pcm[i*2])&&std::fabs(pcm[i*2])<=1);
            assert(std::fabs(pcm[i*2+1]-pcm[i*2]*0.5f)<0.00001f);
        }
    }
    assert(level.song_lufs<0&&level.gain_db>first&&level.gain_db<=first+2);
    for(unsigned i=0;i<block;++i){pcm[i*2]=10;pcm[i*2+1]=-10;}
    zm_level_process(&level,pcm,block);
    assert(pcm[0]>ZM_LEVEL_KNEE&&pcm[0]<1&&pcm[1]<-ZM_LEVEL_KNEE&&pcm[1]>-1);
    zm_level_init(&level,rate,ZM_LEVEL_BASE_DB,ZM_LEVEL_MIN_DB);
    std::memset(pcm,0,sizeof pcm);
    for(unsigned i=0;i<rate*8/block;++i)zm_level_process(&level,pcm,block);
    assert(!level.blocks&&level.gain_db==first&&pcm[0]==0&&pcm[1]==0);
    std::puts("R-Type VDAC4 level: quiet stereo gain, silence gate and soft peak limiting passed");
}
