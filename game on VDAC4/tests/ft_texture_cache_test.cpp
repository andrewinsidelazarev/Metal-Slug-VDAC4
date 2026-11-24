#include "ft_texture_cache.h"
#include <array>
#include <cassert>
#include <cstring>
#include <cstdio>
int main() {
    static mslug::FtTextureCache cache;cache.reset();
    std::array<unsigned,mslug::FtTextureCache::key_bytes/4> key{};
    mslug::FtTextureCache::Texture t{},found{};
    for(unsigned bank=0;bank<3;++bank) {
        cache.begin(bank);
        std::array<unsigned,mslug::FtTextureCache::pages> addresses{};
        for(unsigned n=0;n<addresses.size();++n) {
            key[0]=n;assert(cache.store(key.data(),sizeof key,64,448,0,t));
            assert(t.palette/0x100000==bank&&t.source==t.palette+64);
            for(unsigned j=0;j<n;++j)assert(addresses[j]!=t.palette);
            addresses[n]=t.palette;
        }
        key[0]=99999;assert(!cache.store(key.data(),sizeof key,64,448,0,t));
        key[0]=0;assert(cache.find(key.data(),sizeof key,found)&&found.palette==addresses[0]);
        key.back()=1;assert(!cache.find(key.data(),sizeof key,found));key.back()=0;
    }
    cache.begin(0);key[0]=0;assert(cache.find(key.data(),sizeof key,found));
    // Noncached allocations from the previous use of this bank are reusable;
    // the matching retained texture remains pinned while its new DL is built.
    key[0]=123456;assert(cache.store(key.data(),sizeof key,1024,4096,0,t));
    assert(t.palette>=found.source+found.pixel_bytes||t.source+t.pixel_bytes<=found.palette);
    cache.shared(true);cache.begin(1,4096);key[0]=1;assert(cache.store(key.data(),sizeof key,64,448,0,t));
    assert(t.palette>=0x100000);cache.submitted();
    cache.begin(2,4096);assert(cache.find(key.data(),sizeof key,found)&&found.source==t.source);assert(!cache.find_elsewhere(key.data(),sizeof key,found));cache.submitted();
    cache.begin(0,4096);cache.clear_bank(0);assert(cache.find(key.data(),sizeof key,found)&&found.source==t.source);
    // Fill every metadata slot with zero-sized forms, then retire generations.
    // Current/previous entries stay protected while old records are evicted.
    cache.shared(true);cache.begin(1,4096);
    constexpr unsigned capacity=mslug::FtTextureCache::banks*mslug::FtTextureCache::slots;
    for(unsigned i=0;i<capacity;++i){key[0]=i;assert(cache.store(key.data(),sizeof key,0,0,0,t));}
    key[0]=capacity;assert(!cache.store(key.data(),sizeof key,0,0,0,t));cache.submitted();
    cache.begin(2,4096);for(unsigned i=0;i<16;++i){key[0]=i;assert(cache.find(key.data(),sizeof key,found));}cache.submitted();
    cache.begin(0,4096);key[0]=capacity;assert(!cache.store(key.data(),sizeof key,0,0,0,t));cache.submitted();
    cache.begin(1,4096);
    for(unsigned i=0;i<100;++i){key[0]=capacity+i;assert(cache.store(key.data(),sizeof key,0,0,0,t));}
    for(unsigned i=0;i<16;++i){key[0]=i;assert(cache.find(key.data(),sizeof key,found));}
    key[0]=16;assert(!cache.find(key.data(),sizeof key,found));
    cache.submitted();
    cache.clear_bank(1);
    for(unsigned i=0;i<100;++i){key[0]=capacity+i;assert(cache.find(key.data(),sizeof key,found));}
    for(unsigned i=0;i<capacity-116;++i){key[0]=capacity+100+i;assert(cache.store(key.data(),sizeof key,0,0,0,t));}
    key[0]=999999;assert(!cache.store(key.data(),sizeof key,0,0,0,t));
    std::puts("Persistent FT atlas: protected generations, all 2304 slots, LRU eviction, free-slot reuse and temporary overflow passed");
}
