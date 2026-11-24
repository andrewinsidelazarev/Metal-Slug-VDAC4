#include "object_scene.h"
#include "object_assets.h"
#include "object_key.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Object scene line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
struct Memory {
    std::vector<uint8_t> bytes;unsigned reads=0,allocations=0;bool disabled=false;
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned n){auto& s=*static_cast<Memory*>(p);CHECK(!s.disabled);++s.reads;if(at>s.bytes.size()||n>s.bytes.size()-at)return false;std::memcpy(out,s.bytes.data()+at,n);return true;}
    static void* alloc(void* p,unsigned n){++static_cast<Memory*>(p)->allocations;return std::malloc(n);}
    static void free(void* p,void* out){--static_cast<Memory*>(p)->allocations;std::free(out);}
};
std::vector<uint8_t> load(const char* path){std::ifstream f(path,std::ios::binary|std::ios::ate);CHECK(f);size_t n=size_t(f.tellg());std::vector<uint8_t> b(n);f.seekg(0);f.read(reinterpret_cast<char*>(b.data()),n);CHECK(size_t(f.gcount())==n);return b;}
uint32_t color(uint16_t w){unsigned dark=w>>15,r=((w>>7)&30)|((w>>14)&1),g=((w>>3)&30)|((w>>13)&1),b=((w<<1)&30)|((w>>12)&1);return 0xff000000u|((((r<<1)|!dark)*255/63)<<16)|((((g<<1)|!dark)*255/63)<<8)|(((b<<1)|!dark)*255/63);}
int main(int argc,char** argv){
    CHECK(argc>=3);uint32_t digest[4];mslug::ObjectKey empty;empty.finish(digest);
    const uint32_t e[]={0xd98c1dd4,0x04b2008f,0x980980e9,0x7e42f8ec};CHECK(!std::memcmp(digest,e,16));
    mslug::ObjectKey abc;abc.update(reinterpret_cast<const uint8_t*>("abc"),3);abc.finish(digest);
    const uint32_t a[]={0x98500190,0xb04fd23c,0x7d3f96d6,0x727fe128};CHECK(!std::memcmp(digest,a,16));
    Memory memory;memory.bytes=load(argv[1]);mslug::VideoIo io{};io.context=&memory;io.allocate=Memory::alloc;io.deallocate=Memory::free;
    {
        mslug::ObjectAssets assets;CHECK(assets.start({&memory,Memory::read},io,0,unsigned(memory.bytes.size())));memory.disabled=true;unsigned reads=memory.reads,total=0;
        static mslug::ObjectScene out,shifted;static mslug::ObjectSceneEncoder encoder;
        for(int file=2;file<argc;++file){auto capture=load(argv[file]);const auto* h=reinterpret_cast<const uint32_t*>(capture.data());CHECK(!std::memcmp(h,"MSSCENE1",8)&&h[15]==capture.size());
            std::vector<uint16_t> vram(65536);std::memcpy(vram.data(),capture.data()+h[4],131072);
            std::array<uint32_t,381> writers{},contexts{},serials{};
            for(unsigned n=0;n<381;++n){std::memcpy(&writers[n],capture.data()+h[6]+n*8,4);std::memcpy(&contexts[n],capture.data()+h[6]+n*8+4,4);serials[n]=unsigned(file);}
            std::array<uint32_t,4096> colors{};const auto* pal=reinterpret_cast<const uint16_t*>(capture.data()+h[8]+h[12]*8192);
            for(unsigned n=0;n<4096;++n)colors[n]=color(pal[n]);
            CHECK(encoder.capture(out,vram.data(),writers.data(),contexts.data(),colors.data(),h[13]!=0,uint8_t(h[14]),serials.data()));
            CHECK(out.count&&encoder.source_hashes()==out.count);
            for(unsigned n=0;n<out.count;++n){const auto& s=out.sprites[n];auto* source=assets.find(s.key);CHECK(source&&source->width==16&&source->height==16*(s.rows>32?32:s.rows));
                for(unsigned row=0;row<32;++row)CHECK(s.tiles[row]==(unsigned(vram[s.column*64+row*2])|(unsigned(vram[s.column*64+row*2+1])<<16)));}
            for(unsigned n=0;n<381;++n){vram[0x8400+n]^=0x180;vram[0x8200+n]^=0x200;vram[0x8000+n]^=0x108;}
            colors[23]^=0xffffff;
            CHECK(encoder.capture(shifted,vram.data(),writers.data(),contexts.data(),colors.data(),h[13]!=0,uint8_t(h[14]+1),serials.data()));
            CHECK(encoder.source_hashes()==0&&shifted.count==out.count);
            for(unsigned n=0;n<out.count;++n)CHECK(!std::memcmp(out.sprites[n].key,shifted.sprites[n].key,16));
            unsigned col=out.sprites[0].column,rows=out.sprites[0].rows>32?32:out.sprites[0].rows;
            for(unsigned y=0;y<rows;++y){auto& attr=vram[col*64+y*2+1];attr=uint16_t((attr&255)|(((attr>>8)+7)&255)<<8);}++serials[col];
            CHECK(encoder.capture(shifted,vram.data(),writers.data(),contexts.data(),colors.data(),h[13]!=0,uint8_t(h[14]),serials.data()));
            CHECK(encoder.source_hashes()==1&&!std::memcmp(out.sprites[0].key,shifted.sprites[0].key,16));
            for(unsigned n=0;n<out.sprites[0].palette_count;++n)CHECK(shifted.sprites[0].palettes[n]==((out.sprites[0].palettes[n]+7)&255));
            vram[col*64]^=1;++serials[col];CHECK(encoder.capture(shifted,vram.data(),writers.data(),contexts.data(),colors.data(),h[13]!=0,uint8_t(h[14]),serials.data()));
            CHECK(encoder.source_hashes()==1&&std::memcmp(out.sprites[0].key,shifted.sprites[0].key,16));
            writers[col]=0;CHECK(!encoder.capture(shifted,vram.data(),writers.data(),contexts.data(),colors.data(),false,0,serials.data())&&encoder.error_column()==col);
            total+=out.count;
        }
        CHECK(memory.reads==reads);std::printf("%u native sprite/background instances resolve to prepared sources; motion/shrink/colours hash zero sources; palette remap preserves IDs; no metadata I/O\n",total);
        std::printf("Compact scene=%zu bytes; encoder=%zu bytes\n",sizeof(out),sizeof(encoder));
    }
    CHECK(memory.allocations==0);
}
