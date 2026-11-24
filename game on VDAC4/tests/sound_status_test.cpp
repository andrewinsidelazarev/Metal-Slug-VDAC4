// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstddef>
extern "C" {
void ms_sound_status_init(const uint8_t* const*,const size_t*,int);
void ms_sound_status_write(int,uint8_t);uint8_t ms_sound_status_read(int);
void ym2610_init(const uint8_t* const*,const size_t*,int);
void ym2610_write(int,uint8_t);uint8_t ym2610_read(int);void ym2610_generate(int16_t*,size_t);
}
int64_t now;
extern "C" int64_t ms_sound_clock(){return now;}
void write(unsigned reg,unsigned value){int p=reg>=256?2:0;ym2610_write(p,reg&255);ym2610_write(p+1,value);ms_sound_status_write(p,reg&255);ms_sound_status_write(p+1,value);}
int main(){
    unsigned worst=0;
    for(unsigned type=0;type<2;++type)for(unsigned length=1;length<=8;length*=2){
        now=0;ym2610_init(nullptr,nullptr,0);ms_sound_status_init(nullptr,nullptr,0);write(0x1c,0);
        if(!type){write(0x110,0);write(0x118,0);write(0x120,length-1);write(0x128,0);write(0x100,1);}
        else{write(0x12,0);write(0x13,0);write(0x14,length-1);write(0x15,0);write(0x19,0);write(0x1a,128);write(0x10,128);}
        unsigned original=0,shadow=0,bit=type?128:1;int16_t pcm[2];
        for(unsigned i=1;i<length*4096;++i){
            ym2610_generate(pcm,1);now=int64_t(i)*72;
            if(!original&&(ym2610_read(2)&bit))original=i;
            if(!shadow&&(ms_sound_status_read(2)&bit))shadow=i;
            if(original&&shadow)break;
        }
        assert(original&&shadow);unsigned difference=original>shadow?original-shadow:shadow-original;
        if(difference>worst)worst=difference;
        std::printf("EOS %c blocks=%u original=%u shadow=%u\n",type?'B':'A',length,original,shadow);
        assert(difference<=4);
        write(0x1c,bit);assert(!(ym2610_read(2)&bit)&&!(ms_sound_status_read(2)&bit));
    }
    std::printf("Status-only EOS: maximum difference %u chip samples\n",worst);
}
