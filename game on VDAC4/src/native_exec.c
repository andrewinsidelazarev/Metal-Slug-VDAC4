// SPDX-License-Identifier: MIT
// Native-only VDAC4 dispatcher. IRQ entry follows neogeorecomp exec.c (MIT,
// Copyright 2026 sp00nznet); no Musashi, dense PC tables or interpreter fallback.
#include "ng_internal.h"
#include <neogeorecomp/bus.h>
#include <stdio.h>
#include <string.h>
#ifndef NG_TARGET
#include <stdlib.h>
static const char* profile_path;
static uint32_t page_counts[4096];
uint64_t ng_irq1_count;
void (*ng_irq1_hook)(uint64_t);
#endif
extern ng_func_t ms_native_lookup(uint32_t pc);
extern void ms_native_fault(uint32_t pc);
uint8_t ng_irq_pending;
uint64_t exec_native_blocks, exec_interp_instrs;
uint32_t ms_native_fault_pc;
static int faulted;

void ng_bad_dispatch(uint32_t pc) {
    ms_native_fault_pc = pc; faulted = 1; CPU.stopped = 1;
    ms_native_fault(pc);
}
void exec_init(const ng_func_entry_t* funcs, size_t count, int interp_only) {
    (void)funcs; (void)count;
    faulted = 0; ms_native_fault_pc = 0;
    exec_native_blocks = exec_interp_instrs = 0;
#ifndef NG_TARGET
    profile_path=getenv("MS_NATIVE_PROFILE");memset(page_counts,0,sizeof page_counts);
    ng_irq1_count=0;
#endif
    if (interp_only) ng_bad_dispatch(0xFFFFFF);
}
void exec_set_verify(int on) { if (on) ng_bad_dispatch(0xFFFFFE); }
void exec_irq_changed(void) {}
void exec_event_changed(int64_t at) { if (at < ng_next_event) ng_next_event = at; }
static void take_irq(int level) {
#ifndef NG_TARGET
    if(level==1){++ng_irq1_count;if(ng_irq1_hook)ng_irq1_hook(ng_irq1_count);}
#endif
    uint16_t old = ng_get_sr();
    CPU.stopped = 0;
    ng_set_sr((uint16_t)(((old | 0x2000) & ~0x8700) | (level << 8)));
    ng_push32(CPU.pc); ng_push16(old);
    CPU.pc = ng_r32(0x60 + (uint32_t)level * 4);
    ng_cycles += 44;
}
void exec_run(int64_t until) {
#ifdef NG_TARGET
    extern void ms_native_checkpoint(uint32_t pc);
    ms_native_checkpoint(CPU.pc);
#endif
    ng_next_event = until;
    while (!faulted && ng_cycles < ng_next_event) {
        int level = ng_irq_level();
        if (level > CPU.ipl || level == 7) take_irq(level);
        if (CPU.stopped) { ng_cycles = ng_next_event; break; }
        ng_func_t fn = ms_native_lookup(CPU.pc);
        if (!fn) { ng_bad_dispatch(CPU.pc); break; }
#ifndef NG_TARGET
        if(profile_path)++page_counts[(CPU.pc>>12)&4095];
#endif
        fn();
        ++exec_native_blocks;
    }
    if (faulted) ng_cycles = until;
}
void exec_reset(void) {
    memset(&ng_cpu, 0, sizeof(ng_cpu));
    CPU.s = 1; CPU.ipl = 7; CPU.a[7] = ng_r32(0); CPU.pc = ng_r32(4);
}
void exec_report(void) {
#ifndef NG_TARGET
    if(profile_path){FILE* out=fopen(profile_path,"w");if(out){for(unsigned i=0;i<4096;++i)if(page_counts[i])fprintf(out,"%06X %u\n",i<<12,page_counts[i]);fclose(out);}}
#endif
    fprintf(stderr, "[exec] native blocks %llu, interpreted instructions 0, %u uncovered entry points\n",
            (unsigned long long)exec_native_blocks, faulted ? 1u : 0u);
}
int exec_dump_misses(const char* path) {
    FILE* file = fopen(path, "w");
    if (!file) return -1;
    if (faulted) fprintf(file, "%06X\n", ms_native_fault_pc);
    fclose(file); return faulted ? -1 : 0;
}
