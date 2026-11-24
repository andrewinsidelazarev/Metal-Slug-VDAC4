// SPDX-License-Identifier: MIT
#include <cstdlib>
#include <cstdio>
#include <new>
#include <cstdint>
#include <cstddef>
static size_t used,allocations;
void* operator new(size_t n) {used+=(n+15)&~size_t(15);++allocations;if(auto p=std::malloc(n)) return p;std::abort();}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete(void* p,size_t) noexcept {std::free(p);}
extern "C" uint8_t ms_vrom_read8(uint32_t) {return 0;}
extern "C" void ym2610_init(const uint8_t* const*,const size_t*,int);
extern "C" void ym2610_shutdown();
extern "C" void ym2610_generate(int16_t*,size_t);
int main() {
    for(unsigned run=0;run<3;++run) {
        used=allocations=0;ym2610_init(nullptr,nullptr,0);
        size_t initial=used;int16_t pcm[512*2];
        for(unsigned i=0;i<100;++i) ym2610_generate(pcm,512);
        std::printf("YMFM run %u: %zu bytes, %zu allocations, runtime allocation %zu\n",run,used,allocations,used-initial);
        if(used!=initial||used>16384) return 1;
        ym2610_shutdown();
    }
}
