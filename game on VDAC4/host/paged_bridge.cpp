// SPDX-License-Identifier: MIT
#include "paged_rom.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
static const uint8_t* program;
static size_t program_size;
static uint8_t cache[16 * mslug::PagedRom::page_bytes];
static mslug::PagedRom rom;
static bool read(void*, uint32_t offset, uint8_t* out, unsigned bytes) {
    if(offset>program_size || bytes>program_size-offset) return false;
    std::memcpy(out,program+offset,bytes);return true;
}
extern "C" void ms_prom_attach(uint8_t* data,size_t bytes) {
    program=data;program_size=bytes;
    if(!rom.start(cache,128,0,uint32_t(bytes),{nullptr,read},11)) std::abort();
}
extern "C" uint8_t ms_prom_read8(uint32_t index) {
    if(index>=program_size) std::abort();
    uint8_t result=rom.read8(index);if(rom.failed()) std::abort();return result;
}
extern "C" uint16_t ms_prom_read16(uint32_t index){
    if(index+1>=program_size)std::abort();
    uint16_t result=rom.read16(index);if(rom.failed())std::abort();return result;
}
