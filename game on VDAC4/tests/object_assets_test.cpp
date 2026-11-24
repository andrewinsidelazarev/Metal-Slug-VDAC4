#include "object_assets.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Object assets line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
using mslug::ObjectAssets;
struct State {
    std::ifstream file;std::map<void*,unsigned> blocks;
    unsigned live=0,peak=0,limit=512*1024,calls=0,fail=~0u,corrupt=~0u;bool disabled=false;
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned n){auto& s=*static_cast<State*>(p);++s.calls;CHECK(!s.disabled);
        if(at<=s.fail&&s.fail-at<n)return false;
        s.file.clear();s.file.seekg(at);s.file.read(reinterpret_cast<char*>(out),n);if(unsigned(s.file.gcount())!=n)return false;
        if(at<=s.corrupt&&s.corrupt-at<n)out[s.corrupt-at]^=1;return true;}
    static void* allocate(void* p,unsigned n){auto& s=*static_cast<State*>(p);n+=16;if(n>s.limit-s.live)return nullptr;
        void* out=std::malloc(n);CHECK(out);s.blocks[out]=n;s.live+=n;s.peak=std::max(s.peak,s.live);return out;}
    static void release(void* p,void* out){auto& s=*static_cast<State*>(p);auto at=s.blocks.find(out);CHECK(at!=s.blocks.end());s.live-=at->second;s.blocks.erase(at);std::free(out);}
    mslug::VideoIo io(){mslug::VideoIo io{};io.context=this;io.allocate=allocate;io.deallocate=release;return io;}
    template<class T>T disk(uint32_t at){T value;file.clear();file.seekg(at);file.read(reinterpret_cast<char*>(&value),sizeof value);CHECK(unsigned(file.gcount())==sizeof value);return value;}
};
int main(int argc,char** argv){
    CHECK(argc==2);State s;s.file.open(argv[1],std::ios::binary);CHECK(s.file);s.file.seekg(0,std::ios::end);unsigned bytes=unsigned(s.file.tellg());
    uint32_t h[32];CHECK(State::read(&s,0,reinterpret_cast<uint8_t*>(h),sizeof h));
    if(h[2]==4)s.limit=544*1024;
    {ObjectAssets assets;CHECK(assets.start({&s,State::read},s.io(),0,bytes));CHECK(assets.count()==h[4]);
        CHECK(assets.metadata_bytes()==h[4]*24+h[5]*16+(h[2]==4?32768:0));unsigned reads=s.calls;s.disabled=true;
        for(unsigned i=0;i<h[4];++i){auto expected=s.disk<ObjectAssets::Source>(h[6]+i*24);auto* actual=assets.find(expected.key);CHECK(actual&&!std::memcmp(actual,&expected,24));CHECK(assets.find(expected.key)==actual);}
        CHECK(assets.lookup_hits()>=h[4]);
        for(unsigned i=0;i<h[5];++i){auto expected=s.disk<ObjectAssets::Part>(h[7]+i*16);CHECK(!std::memcmp(&assets.part(i),&expected,16));
            ObjectAssets::Range range{};CHECK(assets.range(expected.offset,expected.bytes,range));
            CHECK(range.file+range.offset==expected.offset&&range.bytes>=range.offset+expected.bytes);
            if(h[2]>=3)CHECK(!(range.file&32767)&&range.bytes==32768);
            else CHECK(range.file==expected.offset&&range.bytes==expected.bytes&&!range.offset);
        }
        ObjectAssets::Range bad{};CHECK(!assets.range(h[8]-1,512,bad));CHECK(!assets.range(bytes,512,bad));CHECK(!assets.range(h[8],0,bad));
        if(h[2]>=3)CHECK(!assets.range(h[8]+32760,512,bad));
        if(h[2]==4){CHECK(assets.universal());for(unsigned code=0;code<131072;code+=127){ObjectAssets::Range range{};bool nonempty=false;
            CHECK(assets.tile(code,range,nonempty));bool expected=(s.disk<uint8_t>(h[29]+16384+code/8)>>(code&7))&1;CHECK(nonempty==expected);
            if(nonempty){uint32_t at=s.disk<uint32_t>(h[29]+(code/128)*4);CHECK(range.file==at&&range.bytes==32768&&range.offset==(code%128)*256);}}
            bool nonempty;CHECK(!assets.tile(131072,bad,nonempty));}
        for(unsigned bank=0;bank<2;++bank)for(unsigned glyph=0;glyph<4096;++glyph){auto expected=s.disk<ObjectAssets::Part>(h[7]+(h[12+bank]+glyph/64)*16);CHECK(!std::memcmp(&assets.font(bank,glyph),&expected,16));}
        uint32_t missing[4]={};CHECK(!assets.find(missing));unsigned searches=assets.lookup_searches();CHECK(!assets.find(missing)&&assets.lookup_searches()==searches);CHECK(s.calls==reads);
        uint32_t collisions[4][4]{};
        for(unsigned j=0;j<4;++j){
            collisions[j][0]=(j+1)*128;
            CHECK(!assets.find(collisions[j]));
        }
        const unsigned filled=assets.lookup_searches();
        for(unsigned pass=0;pass<3;++pass)for(const auto& key:collisions)CHECK(!assets.find(key));
        CHECK(assets.lookup_searches()==filled&&s.calls==reads);
        s.disabled=false;
        std::printf("%u logical resources, %u parts, 8192 glyphs: zero metadata reads after boot; metadata=%u peak=%u\n",h[4],h[5],assets.metadata_bytes(),s.peak);
    }
    CHECK(!s.live&&s.blocks.empty());
    for(unsigned test=0;test<4;++test){s.limit=test==0?128*1024:512*1024;s.fail=test==1?h[7]+16384:~0u;
        s.corrupt=test==2?h[6]+8:test==3?h[7]+4:~0u;
        {ObjectAssets assets;CHECK(!assets.start({&s,State::read},s.io(),0,bytes));CHECK(std::strstr(assets.error(),test==0?"MEMORY":test==1?"READ":"CRC")||std::strstr(assets.error(),"FORMAT"));}
        CHECK(!s.live&&s.blocks.empty());}
    std::puts("Resident object metadata: exact descriptors, memory/read/CRC failure cleanup passed");
}
