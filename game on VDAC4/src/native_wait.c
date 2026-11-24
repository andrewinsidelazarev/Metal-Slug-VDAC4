// SPDX-License-Identifier: MIT
// NGH-201's idle counter loop crosses the 001/002 translation-page boundary.
// Batch only complete, identical iterations inside the current event horizon.
// RAM, X/N/Z/V/C, cycles and the boundary PC remain those of native execution.
#include "ng_internal.h"
#include <neogeorecomp/cpu.h>
#include <neogeorecomp/bus.h>
#include "native_wait.h"
int ms_native_wait_ready(void){
    int64_t left=ng_next_event-ng_cycles;
    if(CPU.pc!=0x001fe2||left<195||left>0x100000)return 0;
    const uint8_t* ram=bus_wram();return ram[0x6ede]!=0&&ram[0x6ed9]<=1;
}
void ms_native_wait_run(void){
    uint8_t* ram=bus_wram();unsigned loops=((unsigned)(ng_next_event-ng_cycles)+9)/102;
    unsigned counter=((unsigned)ram[0x6ee0]<<8)|ram[0x6ee1];
    counter=(counter+loops)&65535;
    ram[0x6ee0]=(uint8_t)(counter>>8);ram[0x6ee1]=(uint8_t)counter;ram[0x6edd]=0;
    CPU.x=counter==0;CPU.n=CPU.c=ram[0x6ed9]==0;CPU.z=ram[0x6ed9]==1;CPU.v=0;
    ng_cycles+=(int64_t)loops*102;CPU.pc=0x001fe2;
}
