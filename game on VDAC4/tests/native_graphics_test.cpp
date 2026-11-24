#include "native_graphics.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
using mslug::NativeGraphics;
struct State {
    std::ifstream file;std::vector<uint8_t> memory;std::map<void*,unsigned> blocks;
    unsigned live=0,peak=0,limit=640*1024,fail_at=~0u,corrupt_at=~0u;
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned bytes){auto& s=*static_cast<State*>(p);
        if(at<=s.fail_at&&s.fail_at-at<bytes)return false;
        if(!s.memory.empty()){if(at>s.memory.size()||bytes>s.memory.size()-at)return false;std::memcpy(out,s.memory.data()+at,bytes);}
        else{s.file.clear();s.file.seekg(at);s.file.read(reinterpret_cast<char*>(out),bytes);if(unsigned(s.file.gcount())!=bytes)return false;}
        if(at<=s.corrupt_at&&s.corrupt_at-at<bytes)out[s.corrupt_at-at]^=1;
        return true;
    }
    static void* allocate(void* p,unsigned bytes){auto& s=*static_cast<State*>(p);unsigned need=bytes+16;
        if(need>s.limit-s.live)return nullptr;void* block=std::malloc(bytes);CHECK(block);std::memset(block,0xa5,bytes);
        s.blocks[block]=need;s.live+=need;s.peak=std::max(s.peak,s.live);return block;
    }
    static void release(void* p,void* block){auto& s=*static_cast<State*>(p);auto i=s.blocks.find(block);CHECK(i!=s.blocks.end());s.live-=i->second;s.blocks.erase(i);std::free(block);}
    mslug::VideoIo io(){mslug::VideoIo x{};x.context=this;x.allocate=allocate;x.deallocate=release;return x;}
};
static uint32_t crc(const void* p,unsigned n){auto* b=static_cast<const uint8_t*>(p);uint32_t c=~0u;for(unsigned i=0;i<n;++i){c^=b[i];for(unsigned k=0;k<8;++k)c=(c>>1)^(0xedb88320u&uint32_t(-int(c&1)));}return ~c;}
static void hashes(const uint32_t* key,uint32_t* h){h[0]=key[2]^(key[0]*2654435761u)^(key[1]*0x85ebca6bu);h[1]=key[3]^(key[0]*0xc2b2ae35u)^(key[1]*0x9e3779b1u);}
int main(int argc,char** argv){
    CHECK(argc==2);State s;s.file.open(argv[1],std::ios::binary);CHECK(s.file);s.file.seekg(0,std::ios::end);unsigned size=unsigned(s.file.tellg());uint32_t header[16];CHECK(State::read(&s,0,reinterpret_cast<uint8_t*>(header),64));
    {NativeGraphics g;CHECK(g.start({&s,State::read},s.io(),0,size));CHECK(g.index_bytes()==header[4]*12);
        for(unsigned i=0;i<header[4];++i){NativeGraphics::Record expected;CHECK(State::read(&s,header[9]+i*64,reinterpret_cast<uint8_t*>(&expected),64));auto* found=g.find(expected.key);CHECK(found&&!std::memcmp(found,&expected,64));}
        std::printf("All %u records match disk under 640-KiB quota; peak=%u index=%u\n",header[4],s.peak,g.index_bytes());}
    CHECK(s.live==0&&s.blocks.empty());
    for(unsigned test=0;test<3;++test){s.limit=test==0?128*1024:640*1024;s.fail_at=test==1?64+43*16384:~0u;s.corrupt_at=test==2?64+12:~0u;
        {NativeGraphics g;CHECK(!g.start({&s,State::read},s.io(),0,size));CHECK(std::strstr(g.error(),test==0?"MEMORY":test==1?"READ":"CRC"));std::puts(g.error());}
        CHECK(s.live==0&&s.blocks.empty());}
    // Two different high hash words share the same resident 32-bit hash.
    // A third key shares even the full hash but must still be rejected.
    State collision;collision.memory.resize(8192);NativeGraphics::Record records[2]{};
    for(unsigned k=0;k<6;++k)records[0].key[k]=k+1;
    records[1]=records[0];records[1].key[3]^=256;
    struct Disk {uint32_t hash[2],record,crc;};Disk ix[2]{};
    for(unsigned i=0;i<2;++i){hashes(records[i].key,ix[i].hash);ix[i].record=i;ix[i].crc=crc(records+i,64);}
    std::sort(ix,ix+2,[](const Disk& a,const Disk& b){return a.hash[0]<b.hash[0]||(a.hash[0]==b.hash[0]&&a.hash[1]<b.hash[1]);});
    uint32_t h[16]{};std::memcpy(h,"MSNGPU01",8);h[2]=2;h[3]=64;h[4]=2;h[5]=h[6]=8192;h[7]=crc(ix,sizeof ix);h[8]=sizeof ix;h[9]=4096;
    std::memcpy(collision.memory.data(),h,64);std::memcpy(collision.memory.data()+64,ix,sizeof ix);std::memcpy(collision.memory.data()+4096,records,sizeof records);
    {NativeGraphics g;CHECK(g.start({&collision,State::read},collision.io(),0,8192));for(auto& r:records){auto* found=g.find(r.key);CHECK(found&&!std::memcmp(found,&r,64));}auto absent=records[0];++absent.key[4];CHECK(!g.find(absent.key));}
    CHECK(collision.live==0);std::puts("Hash collisions, failed allocation/read and index CRC cleanup passed");
}
