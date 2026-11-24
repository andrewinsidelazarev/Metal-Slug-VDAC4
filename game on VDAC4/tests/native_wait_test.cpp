#include "native_wait.h"
extern "C" {
#include <neogeorecomp/cpu.h>
ng_cpu_t ng_cpu;
int64_t ng_cycles,ng_next_event;
uint64_t ng_icount;
static uint8_t ram[65536];
uint8_t* bus_wram(void){return ram;}
}
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Idle loop test line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
void original(){
    if(CPU.pc==0x1fe2){
        ng_cycles+=20;uint16_t d=uint16_t(ram[0x6ee0])*256+ram[0x6ee1],v=ng_add16(1,d);ram[0x6ee0]=uint8_t(v>>8);ram[0x6ee1]=uint8_t(v);
        ng_cycles+=20;CPU.n=CPU.v=CPU.c=0;CPU.z=1;ram[0x6edd]=0;
        ng_cycles+=20;ng_cmp8(0,ram[0x6ede]);ng_cycles+=10;if(CPU.z){CPU.pc=0x2004;return;}ng_cycles+=2;
        ng_cycles+=20;ng_cmp8(1,ram[0x6ed9]);CPU.pc=0x2002;
    }else{CHECK(CPU.pc==0x2002);ng_cycles+=10;if(CC_LS)CPU.pc=0x1fe2;else{ng_cycles-=2;CPU.pc=0x2004;}}
}
int main(){
    unsigned cases=0,batches=0;uint8_t before[65536],expected[65536];
    for(unsigned i=0;i<65536;++i)before[i]=uint8_t(i*47+(i>>7));
    for(unsigned horizon=1;horizon<=1536;++horizon)for(unsigned count:{0u,1u,65534u,65535u})for(unsigned flag=0;flag<2;++flag)for(unsigned entry:{0x1fe2u,0x2002u}){
        std::memcpy(ram,before,sizeof ram);ram[0x6ee0]=uint8_t(count>>8);ram[0x6ee1]=uint8_t(count);ram[0x6ede]=1;ram[0x6ed9]=uint8_t(flag);
        ng_cpu_t start{};for(unsigned i=0;i<8;++i){start.d[i]=i*0x1020304u;start.a[i]=i*0x1928374u;}
        start.pc=entry;start.x=uint8_t(horizon&1);start.s=1;start.ipl=2;CPU=start;ng_cmp8(1,uint8_t(flag));start=CPU;
        int64_t began=0x100000002ll+horizon;ng_cycles=began;ng_next_event=began+horizon;
        while(ng_cycles<ng_next_event)original();
        ng_cpu_t result=CPU;int64_t cycles=ng_cycles;std::memcpy(expected,ram,sizeof ram);
        std::memcpy(ram,before,sizeof ram);ram[0x6ee0]=uint8_t(count>>8);ram[0x6ee1]=uint8_t(count);ram[0x6ede]=1;ram[0x6ed9]=uint8_t(flag);CPU=start;ng_cycles=began;
        while(ng_cycles<ng_next_event){if(ms_native_wait_ready()){ms_native_wait_run();++batches;}else original();}
        CHECK(ng_cycles==cycles&&!std::memcmp(&CPU,&result,sizeof CPU)&&!std::memcmp(ram,expected,sizeof ram));++cases;
    }
    CPU.pc=0x1fe2;ng_cycles=0;ng_next_event=1000;ram[0x6ede]=0;CHECK(!ms_native_wait_ready());ram[0x6ede]=1;ram[0x6ed9]=2;CHECK(!ms_native_wait_ready());
    ram[0x6ed9]=0;CPU.pc=0x1fe0;CHECK(!ms_native_wait_ready());CPU.pc=0x1fe2;ng_next_event=0x100001;CHECK(!ms_native_wait_ready());
    std::printf("Idle wait passed: %u boundary/wrap/flag cases, %u batches; exact RAM/CPU/PC/cycles\n",cases,batches);
}
