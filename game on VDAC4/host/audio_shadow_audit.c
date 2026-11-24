// SPDX-License-Identifier: MIT
#include "audio_events.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned u32(const unsigned char* p){return p[0]|(unsigned)p[1]<<8|(unsigned)p[2]<<16|(unsigned)p[3]<<24;}
void ms_audio_event(unsigned kind,uint32_t descriptor,uint32_t clock){
    static unsigned char header[32768];static unsigned count;
    if(!count){FILE* f=fopen("build/assets/MSAUDIO.DAT","rb");if(!f)abort();size_t n=fread(header,1,sizeof header,f);fclose(f);if(n!=sizeof header)abort();count=u32(header+20);}
    if(kind==MS_AUDIO_MUSIC||kind==MS_AUDIO_EFFECT){
        unsigned i;for(i=0;i<count;++i)if(u32(header+64+i*48)==descriptor)break;
        if(i==count){fprintf(stderr,"Missing sound descriptor %x\n",descriptor);abort();}
        fprintf(stderr,"[offline-sound] %u %u %x\n",clock,kind,descriptor);
    }
}
void ms_audio_driver_state(uint32_t clock,unsigned attenuation){(void)clock;(void)attenuation;}
void ms_z80_fault(const char* text,unsigned value){fprintf(stderr,text,value);abort();}
