// SPDX-License-Identifier: MIT
// PC-only ROM sound driver. This translation unit exposes its state to the
// offline catalogue builder; the ESP will not link the YM synthesizer.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
int64_t ng_cycles;
#define ym2610_write capture_write
#define z80_step capture_step
#include "audio.c"
#undef ym2610_write
#undef z80_step
extern void z80_step(z80*);
typedef struct {uint32_t sample,hash1,hash2,active;} CaptureMark;
static CaptureMark marks[1000000];
static unsigned mark_count,descriptor,type,start_sample;
void capture_step(z80* z) {
    if(!s_use_bios_rom&&(z->pc==0x4fa3||z->pc==0x5084)){
        descriptor=z->ix<0x8000?z->ix:s_bank[3]+(z->ix&0x3fff);
        type=z->pc==0x4fa3?1:2;start_sample=(uint32_t)(s_z80_clock/72);
    }
    if(!s_use_bios_rom&&z->pc==0x1e58&&mark_count<1000000){
        uint32_t h1=2166136261u,h2=0x9e3779b9u,active=0;
        unsigned first=type==2?0x5f2:0x3fc,channels=type==2?8:14;
        for(unsigned channel=0;channel<channels;++channel){
            unsigned at=first+channel*35;
            active|=s_ram[at]|s_ram[at+1];
            const unsigned fields[]={4,20,21,22};
            for(unsigned i=0;i<sizeof fields/sizeof fields[0];++i){unsigned b=fields[i];h1=(h1^s_ram[at+b])*16777619u;h2=(h2+s_ram[at+b])*0x85ebca6bu;}
        }
        if(type!=2)for(unsigned at=0x5e7;at<=0x5e8;++at){h1=(h1^s_ram[at])*16777619u;h2=(h2+s_ram[at])*0x85ebca6bu;}
        marks[mark_count++]=(CaptureMark){(uint32_t)(s_z80_clock/72),h1,h2,active};
    }
    z80_step(z);
}
extern void ym2610_write(int,uint8_t);
typedef struct {uint32_t sample;uint16_t reg;uint8_t value,pad;} CaptureEvent;
static CaptureEvent events[1000000];
static unsigned event_count,addresses[2];
void capture_write(int port,uint8_t value) {
    unsigned part=(unsigned)port>>1;
    if(!(port&1))addresses[part]=value;
    else if(event_count<1000000)events[event_count++]=(CaptureEvent){(uint32_t)s_samples_done,(uint16_t)(part*256+addresses[part]),value,0};
    ym2610_write(port,value);
}
#ifdef _WIN32
#define API __declspec(dllexport)
#else
#define API
#endif
API void ms_capture_init(const uint8_t* m1,const uint8_t* sm1,const uint8_t* vrom) {
    const uint8_t* roms[]={vrom};const size_t sizes[]={0x800000};
    ng_cycles=0;audio_init(m1,0x20000,sm1,roms,sizes,1);
}
API void ms_capture_reset(int bios) {
    ng_cycles=0;s_use_bios_rom=bios;audio_reset();s_cmd=s_reply=0;
    s_ring_head=s_ring_count=0;
    event_count=0;addresses[0]=addresses[1]=0;
    mark_count=descriptor=type=start_sample=0;
}
API void ms_capture_command(unsigned command) {audio_command((uint8_t)command);}
API unsigned ms_capture_render(int16_t* out,unsigned count) {
    ng_cycles+=(int64_t)count*216;audio_sync();
    return (unsigned)audio_take_samples(out,count);
}
API unsigned ms_capture_reply(void) {return audio_reply();}
API void ms_capture_state(uint8_t* out) {memcpy(out,s_ram,sizeof s_ram);}
API unsigned ms_capture_pc(void) {return s_z.pc;}
API unsigned ms_capture_events(CaptureEvent* out,unsigned capacity) {
    unsigned n=event_count<capacity?event_count:capacity;memcpy(out,events,n*sizeof *out);return n;
}
API void ms_capture_clear_events(void) {event_count=0;}
API unsigned ms_capture_marks(CaptureMark* out,unsigned capacity){unsigned n=mark_count<capacity?mark_count:capacity;memcpy(out,marks,n*sizeof *out);return n;}
API unsigned ms_capture_descriptor(void){return descriptor;}
API unsigned ms_capture_type(void){return type;}
API unsigned ms_capture_start(void){return start_sample;}
API void ms_capture_trace(unsigned command) {
    audio_command((uint8_t)command);
    unsigned printed=0;
    for(unsigned i=0;i<100000;++i){
        unsigned pc=s_z.pc;
        if(pc>=0x2050&&pc<0x2200&&printed++<160)
            printf("%04X %02X%02X%02X AF=%02X BC=%02X%02X DE=%02X%02X HL=%02X%02X\n",pc,z_read(0,pc),z_read(0,pc+1),z_read(0,pc+2),s_z.a,s_z.b,s_z.c,s_z.d,s_z.e,s_z.h,s_z.l);
        unsigned long before=s_z.cyc;s_z.int_pending=(s_ym.status&3)!=0;z80_step(&s_z);
        s_z80_clock+=(int64_t)(s_z.cyc-before);ym_update_timers();
    }
    ng_cycles=s_z80_clock*3;fflush(stdout);
}
