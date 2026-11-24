// SPDX-License-Identifier: MIT
// Only the ROM driver's ADPCM end flags. The samples themselves are prepared
// on the PC and played by AudioBank; no YM/ADPCM sound is generated here.
#include "audio_events.h"
#include <stddef.h>
#include <string.h>
static uint8_t registers[2][256],address[2],flags,mask;
static int64_t deadline[7];
static void update(void){int64_t now=ms_sound_clock();for(unsigned i=0;i<7;++i)if(deadline[i]&&now>=deadline[i]){flags|=i==6?0x80:1u<<i;deadline[i]=0;}}
void ms_sound_status_reset(void){memset(registers,0,sizeof registers);memset(deadline,0,sizeof deadline);address[0]=address[1]=flags=0;mask=0xbf;}
void ms_sound_status_init(const uint8_t* const* v,const size_t* sizes,int count){(void)v;(void)sizes;(void)count;ms_sound_status_reset();}
void ms_sound_status_write(int port,uint8_t value){
    unsigned part=(unsigned)port>>1;if(!(port&1)){address[part]=value;return;}update();
    unsigned reg=address[part];registers[part][reg]=value;int64_t now=ms_sound_clock();
    if(part&&reg==0){
        for(unsigned i=0;i<6;++i)if(value&(1u<<i)){
            if(value&0x80)deadline[i]=0;
            else{unsigned start=registers[1][0x10+i]|(unsigned)registers[1][0x18+i]<<8,end=registers[1][0x20+i]|(unsigned)registers[1][0x28+i]<<8;
                deadline[i]=now+(int64_t)((end+1-start)&0xfff)*512*216;}
        }
    }else if(!part&&reg==0x10){
        if(value&1)deadline[6]=0;
        else if(value&0x80){unsigned start=registers[0][0x12]|(unsigned)registers[0][0x13]<<8,end=registers[0][0x14]|(unsigned)registers[0][0x15]<<8,delta=registers[0][0x19]|(unsigned)registers[0][0x1a]<<8;
            flags&=~0x80u;deadline[6]=(value&0x10)||!delta?0:now+(((int64_t)(end+1-start)*512*72*65536+delta-1)/delta);}
    }else if(!part&&reg==0x1c){mask=~value&0xbf;flags&=~value;}
}
uint8_t ms_sound_status_read(int port){update();return port==2?(flags&mask):0;}
