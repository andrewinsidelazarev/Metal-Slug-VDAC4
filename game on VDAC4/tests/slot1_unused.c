// Test scope: actual memory/FIFO/inflate interpreter; image and 3D commands
// deliberately abort if reached. No substitute implementation of MEMCPY.
#include "ft_copro.h"
#include <stdlib.h>
#include <string.h>
size_t ftc_img_state_size(void){return 1;}
void ftc_img_begin(void* s,uint32_t o,void* i){(void)s;(void)o;(void)i;abort();}
void ftc_img_begin_req(void* s,const ftc_img_req_t* r,void* i){(void)s;(void)r;(void)i;abort();}
int ftc_img_run(void* s,const uint8_t* p,size_t n,size_t* used,void(*emit)(void*,const uint8_t*,size_t),void* u){(void)s;(void)p;(void)n;(void)used;(void)emit;(void)u;abort();return 0;}
void ftc_img_get_info(const void* s,ftc_img_info_t* i){(void)s;(void)i;abort();}
void ftc3d_reset(ftc3d_t* g){memset(g,0,sizeof *g);}
void ftc3d_scratch_lost(ftc3d_t* g){(void)g;}
int ftc3d_params(uint32_t code){(void)code;return -1;}
int ftc3d_exec(ftc_t* c){(void)c;abort();return 0;}
