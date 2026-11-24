// SPDX-License-Identifier: MIT
#include <neogeorecomp/neogeo.h>
#include "game.h"
#include <stdio.h>
#include <stdlib.h>
extern const ng_func_entry_t ng_recomp_table[];
extern const size_t ng_recomp_count;
void ms_native_fault(uint32_t pc) {
    fprintf(stderr, "fatal: native-only dispatcher has no executable entry at %06X\n", pc);
    abort();
}
int main(int argc, char** argv) {
    int result=ng_main(argc, argv, &k_mslug, ng_recomp_table, ng_recomp_count);
#ifdef MS_SHADOW_PLAN
    extern void ms_plan_metrics(uint32_t*,uint32_t*,uint32_t*);
    uint32_t frames,strips,palettes;ms_plan_metrics(&frames,&strips,&palettes);
    fprintf(stderr,"[plan] frames %u, peak strips %u, peak palettes %u\n",frames,strips,palettes);
#endif
    return result;
}
void ms_video_fault(const char* message) {
    fprintf(stderr,"fatal video: %s\n",message);
#ifdef MS_SHADOW_PLAN
    extern void ms_plan_metrics(uint32_t*,uint32_t*,uint32_t*);
    uint32_t frames,strips,palettes;ms_plan_metrics(&frames,&strips,&palettes);
    fprintf(stderr,"[plan fault] frame %u strips %u palettes %u\n",frames,strips,palettes);
#endif
    abort();
}
