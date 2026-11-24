// SPDX-License-Identifier: MIT
#include "ft_upload_cache.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Upload cache line %u: %s\n",__LINE__,#x);std::exit(1);}}while(0)
struct Device {
    std::vector<uint8_t> ram=std::vector<uint8_t>(0x300000,0xa5),reference=ram;
    unsigned calls=0,bytes=0;bool fail=false;
    static bool write(void* p,uint32_t at,const uint32_t* data,unsigned n){auto& d=*static_cast<Device*>(p);
        CHECK(!(at&3)&&!(uintptr_t(data)&3)&&at<=0x300000-n*4);++d.calls;d.bytes+=n*4;
        std::memcpy(d.ram.data()+at,data,d.fail?n*2:n*4);return !d.fail;}
    mslug::FtUploadIo io(){return {this,write};}
    void expected(unsigned at,const void* data,unsigned n){std::memcpy(reference.data()+at,data,n);}
    void verify(){CHECK(ram==reference);}
};
int main(){
    mslug::FtUploadCache cache;Device d;std::array<uint32_t,4096> data{};
    for(unsigned i=0;i<data.size();++i)data[i]=i*13451+17;
    CHECK(cache.update(d.io(),0x2c0000,data.data(),4096));CHECK(cache.bytes()==4096&&cache.calls()==1);
    d.expected(0x2c0000,data.data(),4096);d.verify();unsigned calls=d.calls;
    CHECK(cache.update(d.io(),0x2c0000,data.data(),4096));CHECK(!cache.bytes()&&!cache.calls()&&cache.hits()==1&&d.calls==calls);
    data[512]^=0xfedcba98;CHECK(cache.update(d.io(),0x2c0000,data.data(),4096));CHECK(cache.bytes()==4&&cache.calls()==1);
    d.expected(0x2c0000,data.data(),4096);d.verify();
    CHECK(cache.update(d.io(),0x2c0000,data.data(),1024));CHECK(!cache.bytes());
    CHECK(cache.update(d.io(),0x2c0000,data.data(),8192));d.expected(0x2c0000,data.data(),8192);d.verify();
    uint32_t rng=812;auto next=[&](){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;};
    // Larger than the eight-page shadow: changing sizes, sparse changes,
    // complete changes and LRU eviction must equal ordinary full uploads.
    for(unsigned frame=0;frame<4000;++frame){unsigned at=0x2c0000+(next()%48)*4096,n=(next()%4096+1)*4;
        if(at+n>0x300000)n=0x300000-at;
        if(frame%3==0)for(auto& value:data)value=next();else data[next()%data.size()]^=next();
        CHECK(cache.update(d.io(),at,data.data(),n,frame&1?16:0));d.expected(at,data.data(),n);d.verify();}
    CHECK(cache.update(d.io(),0x2fe000,data.data(),8192,16));d.expected(0x2fe000,data.data(),8192);
    data[12]^=1;data[51]^=1;data[1600]^=1;
    CHECK(cache.update(d.io(),0x2fe000,data.data(),8192,16)&&cache.calls()==3&&cache.bytes()==12);
    d.expected(0x2fe000,data.data(),8192);d.verify();
    // A partially failed write invalidates the shadow, so retry restores all
    // bytes even if the first/last changed values subsequently change again.
    d.fail=true;data[10]^=15;CHECK(!cache.update(d.io(),0x2c0000,data.data(),4096));
    d.fail=false;data[700]^=63;CHECK(cache.update(d.io(),0x2c0000,data.data(),4096));
    d.expected(0x2c0000,data.data(),4096);d.verify();
    calls=d.calls;CHECK(!cache.update(d.io(),0x2c0004,data.data(),4096));CHECK(!cache.update(d.io(),0x2ff000,data.data(),8192));
    CHECK(!cache.update(d.io(),0x2c0000,data.data(),4095));CHECK(calls==d.calls);
    using Dl=std::array<uint32_t,2048>;
    struct Dual {
        Dl bank[2]{};unsigned inactive=0;
        static bool patch(void* ctx,uint32_t addr,const uint32_t* src,unsigned n){
            auto& sim=*static_cast<Dual*>(ctx);
            CHECK(addr>=0x300000&&addr<=0x302000-4*n);
            std::memcpy(sim.bank[sim.inactive].data()+(addr-0x300000)/4,src,4*n);return true;
        }
    } slots;
    for(unsigned frame=0;frame<500;++frame){
        const unsigned count=frame%5?2016:12;
        slots.inactive=frame%2;
        data[next()%count]=next();
        CHECK(cache.update_display_list({&slots,Dual::patch},slots.inactive,data.data(),4*count));
        CHECK(!std::memcmp(slots.bank[slots.inactive].data(),data.data(),count*4));
        if(frame%11==0)CHECK(cache.update(d.io(),0x2fc000,data.data(),16384));
    }
    std::puts("Exact RAM_G upload shadows: unchanged=0 bytes, one changed word=4 bytes; 4000 full-reference cases, eviction and partial failure recovery passed");
}
