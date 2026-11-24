// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef void (*MsNativeFunc)(void);
typedef struct {uint32_t address;MsNativeFunc function;} MsNativeEntry;
typedef struct {uint32_t version,count;const MsNativeEntry* entries;} MsNativeModule;
typedef struct {
    uint32_t version;
    void* cpu;
    int64_t *cycles,*next_event;
    uint64_t* icount;
    uint8_t **rmap,**wmap;
    uint8_t (*r8)(uint32_t);
    uint16_t (*r16)(uint32_t);
    void (*w8)(uint32_t,uint8_t);
    void (*w16)(uint32_t,uint16_t);
    void (*set_sr)(uint16_t);
    void (*exception)(int,uint32_t);
    void (*bad_dispatch)(uint32_t);
} MsNativeApi;
