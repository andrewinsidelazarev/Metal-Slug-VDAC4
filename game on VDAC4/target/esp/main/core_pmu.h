// SPDX-License-Identifier: MIT
#pragma once
// Счётчики производительности ядра Xtensa LX7: по два на ядро, доступ через ERI. Каждое ядро
// читает и программирует только свои: логика меряет CPU0, отрисовка — CPU1. Счёт — только на
// уровне задач (TRACELEVEL 0, KRNLCNT 0), прерывания не попадают.
#include <cstdint>
namespace core_pmu {
constexpr uint32_t pgm=0x101000,pm0=0x101080,pmctrl0=0x101100;
inline uint32_t rer(uint32_t at){uint32_t v;asm volatile("rer %0, %1":"=a"(v):"a"(at));return v;}
inline void wer(uint32_t at,uint32_t v){asm volatile("wer %0, %1"::"a"(v),"a"(at));}
constexpr uint32_t ctrl(unsigned select,unsigned mask){return mask<<16|select<<8;}
struct Pair{const char* a;const char* b;uint32_t ca,cb;};
// I_STALL=4, D_STALL=3, INSN=2 (xt_perf_consts.h): кэш-промах I 0x0001,
// кэш-промах D 0x0008, буфер записи 0x0006, все простои I 0x01FF / D 0x01FE.
constexpr Pair pairs[]={
    {"iMiss","dMiss",ctrl(4,0x0001),ctrl(3,0x0008)},
    {"insn","stBuf",ctrl(2,0x8DFF),ctrl(3,0x0006)},
    {"iAll","dAll",ctrl(4,0x01FF),ctrl(3,0x01FE)},
};
constexpr unsigned pair_count=sizeof pairs/sizeof pairs[0];
inline void program(unsigned pair){
    wer(pgm,0);wer(pmctrl0,pairs[pair].ca);wer(pmctrl0+4,pairs[pair].cb);wer(pm0,0);wer(pm0+4,0);wer(pgm,1);
}
}
