#include "object_video.h"
#include "object_hud.h"
#include "object_dma.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <vector>
extern "C" {void sim_init(int);void sim_write(uint32_t,const uint8_t*,uint32_t);void sim_read(uint32_t,uint8_t*,uint32_t);int sim_poll(int);}
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Object video line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
using namespace mslug;
std::vector<uint8_t> load(const std::filesystem::path& path){std::ifstream f(path,std::ios::binary|std::ios::ate);CHECK(f);auto n=size_t(f.tellg());std::vector<uint8_t> b(n);f.seekg(0);f.read(reinterpret_cast<char*>(b.data()),n);CHECK(size_t(f.gcount())==n);return b;}
struct Device {
    std::vector<uint8_t> pack;std::map<uint32_t,uint32_t> sources;std::map<std::vector<uint32_t>,uint32_t> palettes;
    const ObjectAssets* assets=nullptr;unsigned ticks=0,writes=0,reads=0,dma=0,cursor=0x40000,pal_cursor=0,format=15;bool pending=false,locked=false;
    unsigned source_calls=0,palette_calls=0;
    unsigned column_start=0,column_dma=0;
    ObjectDma* cache=nullptr;std::mutex mutex;
    static void lock(void* p){static_cast<Device*>(p)->mutex.lock();}static void unlock(void* p){static_cast<Device*>(p)->mutex.unlock();}
    static void wake(void*){}
    static bool direct(void* p,uint32_t offset,uint32_t at,unsigned bytes){auto& d=*static_cast<Device*>(p);
        CHECK(bytes<=8192&&offset<=d.pack.size()&&bytes<=d.pack.size()-offset);d.dma+=bytes;
        if(d.column_start&&offset>=d.column_start)d.column_dma+=bytes;
        sim_write(at,d.pack.data()+offset,bytes);return true;}
    static bool read_asset(void* p,uint32_t at,uint8_t* out,unsigned n){auto& d=*static_cast<Device*>(p);CHECK(!d.locked);++d.reads;
        if(at>d.pack.size()||n>d.pack.size()-at)return false;std::memcpy(out,d.pack.data()+at,n);return true;}
    static void* alloc(void*,unsigned n){return std::malloc(n);} static void free(void*,void* p){std::free(p);}
    static bool read(void*,uint32_t at,uint32_t* value){sim_read(at,reinterpret_cast<uint8_t*>(value),4);return true;}
    static bool write(void* p,uint32_t at,const uint32_t* data,unsigned n){++static_cast<Device*>(p)->writes;sim_write(at,reinterpret_cast<const uint8_t*>(data),n*4);return true;}
    static uint32_t millis(void* p){return static_cast<Device*>(p)->ticks/100;}
    static void yield(void* p){++static_cast<Device*>(p)->ticks;sim_poll(256);}
    static bool alive(void*){return true;}
    static ObjectReady source(void* context,uint32_t offset,unsigned bytes,uint32_t* ramg){auto& d=*static_cast<Device*>(context);
        ++d.source_calls;
        if(d.pending)return ObjectReady::pending;
        if(d.cache)return d.cache->request(offset,bytes,*ramg);
        auto found=d.sources.find(offset);if(found!=d.sources.end()){*ramg=found->second;return ObjectReady::ready;}
        CHECK(offset<=d.pack.size()&&bytes<=d.pack.size()-offset);d.cursor=(d.cursor+511)&~511;CHECK(d.cursor+bytes<=0x300000);
        *ramg=d.cursor;d.sources[offset]=d.cursor;d.cursor+=bytes;d.dma+=bytes;
        // Device fixture models the Evo DMA destination. No ESP texel decode.
        sim_write(*ramg,d.pack.data()+offset,bytes);return ObjectReady::ready;}
    static bool palette(void* context,const uint32_t* colors,unsigned count,uint32_t* ramg){auto& d=*static_cast<Device*>(context);
        ++d.palette_calls;
        std::vector<uint32_t> key(colors,colors+count);auto found=d.palettes.find(key);
        if(found!=d.palettes.end()){*ramg=found->second;return true;}CHECK(d.pal_cursor+count*4<0x20000);
        *ramg=d.pal_cursor;d.palettes[key]=*ramg;
        if(d.format==15){std::vector<uint16_t> packed;for(auto c:key)packed.push_back(uint16_t(((c>>16)&0xf000)|((c>>12)&0xf00)|((c>>8)&0xf0)|((c>>4)&15)));
            sim_write(*ramg,reinterpret_cast<const uint8_t*>(packed.data()),count*2);d.pal_cursor+=count*2;
        }else{sim_write(*ramg,reinterpret_cast<const uint8_t*>(colors),count*4);d.pal_cursor+=count*4;}return true;}
    static bool page(void* context,bool bios,unsigned page,uint32_t* ramg){auto& d=*static_cast<Device*>(context);
        ObjectAssets::Range range;CHECK(d.assets->range(d.assets->font_page_offset(bios,page),32768,range));
        if(source(context,range.file,range.bytes,ramg)!=ObjectReady::ready)return false;*ramg+=range.offset;return true;}
    static bool empty(void* context,bool bios,unsigned glyph){return static_cast<Device*>(context)->assets->font_empty(bios,glyph);}
};
uint32_t color(uint16_t w){unsigned dark=w>>15,r=((w>>7)&30)|((w>>14)&1),g=((w>>3)&30)|((w>>13)&1),b=((w<<1)&30)|((w>>12)&1);return 0xff000000u|((((r<<1)|!dark)*255/63)<<16)|((((g<<1)|!dark)*255/63)<<8)|(((b<<1)|!dark)*255/63);}
int main(int argc,char** argv){
    CHECK(argc>=5&&argc<=7);Device d;if(argc>=6)d.format=std::atoi(argv[5]);
    const bool use_columns=argc==7&&!std::strcmp(argv[6],"columns");
    const bool expect_capacity=argc==7&&!std::strcmp(argv[6],"capacity");
    const bool force=argc==7&&!use_columns&&!expect_capacity;
    d.pack=load(argv[1]);
    CHECK(d.pack.size()>=2048);
    const bool full_dat=!std::memcmp(d.pack.data(),"MSVDAC4",7);
    CHECK(!use_columns||full_dat);
    unsigned asset_at=0,asset_bytes=unsigned(d.pack.size());
    std::vector<uint8_t> zoom;
    auto section=[&](unsigned row){
        uint32_t extent[2];std::memcpy(extent,d.pack.data()+row+16,sizeof extent);
        CHECK(extent[0]<=d.pack.size()&&extent[1]<=d.pack.size()-extent[0]);
        return std::pair<uint32_t,uint32_t>{extent[0],extent[1]};
    };
    if(full_dat){
        auto [at,len]=section(64+9*32);asset_at=at;asset_bytes=len;
        auto [zoom_at,zoom_len]=section(64+4*32);zoom.assign(d.pack.begin()+zoom_at,d.pack.begin()+zoom_at+zoom_len);
    }else zoom=load(argv[2]);
    CHECK(zoom.size()==65536);
    VideoIo io{};io.context=&d;io.allocate=Device::alloc;io.deallocate=Device::free;ObjectAssets assets;
    CHECK(assets.start({&d,Device::read_asset},io,asset_at,asset_bytes));d.assets=&assets;
    ZoomColumnCatalog catalog;
    if(use_columns){
        CHECK(!std::memcmp(d.pack.data()+1024,"ZCOL",4));
        auto [at,len]=section(1024);d.column_start=at;
        CHECK(catalog.start({&d,Device::read_asset},io,at,len));
    }
    d.locked=true;unsigned metadata_reads=d.reads,total_column_dma=0;
    std::filesystem::path output=argv[4];std::filesystem::create_directories(output);
    for(const auto& entry:std::filesystem::directory_iterator(argv[3])){if(entry.path().extension()!=".bin")continue;
        auto capture=load(entry.path());const auto* h=reinterpret_cast<const uint32_t*>(capture.data());CHECK(!std::memcmp(h,"MSSCENE1",8)&&h[15]==capture.size());
        const auto* vram=reinterpret_cast<const uint16_t*>(capture.data()+h[4]);const auto* origins=reinterpret_cast<const uint32_t*>(capture.data()+h[6]);
        const auto* raw_pal=reinterpret_cast<const uint16_t*>(capture.data()+h[8]+h[12]*8192);
        std::array<uint32_t,381> writers{},contexts{};std::array<uint32_t,4096> colors{};
        for(unsigned i=0;i<381;++i){writers[i]=origins[i*2];contexts[i]=origins[i*2+1];}
        for(unsigned i=0;i<4096;++i)colors[i]=color(raw_pal[i]);
        static ObjectScene scene;static ObjectSceneEncoder encoder;static ObjectVideo video;ObjectHud hud;FtCommands commands;
        static ObjectDma cache;cache.~ObjectDma();new(&cache) ObjectDma();d.cache=&cache;
        CHECK(cache.start({&d,Device::lock,Device::unlock,Device::direct,Device::wake},unsigned(d.pack.size()),0x40000,0x300000));
        CHECK(encoder.capture(scene,vram,writers.data(),contexts.data(),colors.data(),h[13]!=0,uint8_t(h[14])));
        if(force){CHECK(assets.universal());bool changed=false;for(unsigned n=0;n<scene.count;++n){auto& p=scene.sprites[n];
            bool visible=false;for(unsigned line=0;line<224;++line)if(((line+16-p.y)&511)<p.rows*16u)visible=true;
            if(p.kind==1&&p.rows<=4&&p.root==p.column&&p.x<312&&p.x+p.zoom_x+1>8&&visible){std::memset(p.key,0,sizeof p.key);changed=true;break;}}CHECK(changed);}
        sim_init(1);d.sources.clear();d.palettes.clear();d.cursor=0x40000;d.pal_cursor=d.dma=d.column_dma=0;
        CHECK(commands.start({&d,Device::read,Device::write,Device::millis,Device::yield,Device::alive}));
        ObjectVideoIo vio{&d,Device::source,Device::palette,d.format,use_columns?&catalog:nullptr};d.pending=true;unsigned before=d.writes;
        CHECK(video.prepare(scene,assets,zoom.data(),vio,0x20000)==ObjectReady::pending);CHECK(!video.draw(commands)&&d.writes==before);d.pending=false;
        before=d.writes;CHECK(!hud.update(commands,{&d,Device::page,Device::empty},0,0x20000,scene.fix,scene.bios_font));CHECK(before==d.writes);
        while(cache.step()){} // independent worker service, outside preparation
        CHECK(hud.update(commands,{&d,Device::page,Device::empty},0,0x20000,scene.fix,scene.bios_font));
        auto ready=video.prepare(scene,assets,zoom.data(),vio,0x20000);
        CHECK(ready!=ObjectReady::failed);before=d.writes;if(ready==ObjectReady::pending)CHECK(!video.draw(commands)&&before==d.writes);
        while(cache.step()){};ready=video.prepare(scene,assets,zoom.data(),vio,0x20000);
        if(expect_capacity){
            CHECK(ready==ObjectReady::capacity);
            before=d.writes;CHECK(!video.draw(commands)&&d.writes==before);
            std::printf("frame=%u %s, no FIFO writes\n",h[3],video.error());
            cache.abandon_frame();cache.begin_frame(false);
            scene.count=0;
            CHECK(video.prepare(scene,assets,zoom.data(),vio,0x20000)==ObjectReady::ready);
            CHECK(video.draw(commands)&&d.writes>before);
            continue;
        }
        if(ready!=ObjectReady::ready)std::fprintf(stderr,"%s\n",video.error());CHECK(ready==ObjectReady::ready);
        CHECK(video.draw(commands));cache.submitted();std::vector<uint8_t> ram(0x300000);sim_read(0,ram.data(),unsigned(ram.size()));
        std::array<uint32_t,2048> dl{};sim_read(0x300000,reinterpret_cast<uint8_t*>(dl.data()),8192);
        unsigned words=0;while(words<2048&&dl[words])++words;CHECK(words<2048);++words;CHECK(words<=video.words());
        auto prefix=output/("frame-"+std::to_string(h[3]));std::ofstream g(prefix.string()+".ramg",std::ios::binary);g.write(reinterpret_cast<const char*>(ram.data()),ram.size());g.close();
        std::ofstream f(prefix.string()+".dl",std::ios::binary);f.write(reinterpret_cast<const char*>(dl.data()),words*4);f.close();
        before=d.writes;CHECK(hud.update(commands,{&d,Device::page,Device::empty},0,0x20000,scene.fix,scene.bios_font));CHECK(before==d.writes);
        unsigned dma=d.dma;CHECK(video.prepare(scene,assets,zoom.data(),vio,0x20000)==ObjectReady::ready);CHECK(d.dma==dma&&d.reads==metadata_reads);
        std::printf("frame=%u sourcesDMA=%u columnsDMA=%u matches=%u spans=%u culled=%u DL=%u BL616 matrices; warm metadata/DMA/HUD writes=0\n",h[3],dma,d.column_dma,video.zoom_columns(),video.spans(),video.culled(),words);
        total_column_dma+=d.column_dma;
        if(use_columns)continue;
        for(unsigned i=0;i<scene.count;++i){
            const auto sprite=scene.sprites[i];const auto* asset=assets.find(sprite.key);
            if(!asset||asset->count!=1||sprite.x<8||sprite.x>295)continue;
            const auto& part=assets.part(asset->first);
            if(!(part.phases&(1u<<(scene.animation&7))))continue;
            const unsigned original_count=scene.count;const auto first=scene.sprites[0],second=scene.sprites[1];
            scene.sprites[0]=sprite;scene.count=1;d.source_calls=d.palette_calls=0;
            const auto single=video.prepare(scene,assets,zoom.data(),vio,0x20000);
            if(single==ObjectReady::ready&&d.source_calls==1){
                const unsigned palette_calls=d.palette_calls;
                scene.sprites[1]=sprite;scene.sprites[1].x+=8;scene.count=2;
                d.source_calls=d.palette_calls=0;
                CHECK(video.prepare(scene,assets,zoom.data(),vio,0x20000)==ObjectReady::ready);
                CHECK(d.source_calls==1&&d.palette_calls==palette_calls);
                d.pending=true;d.source_calls=d.palette_calls=0;
                CHECK(video.prepare(scene,assets,zoom.data(),vio,0x20000)==ObjectReady::pending);
                CHECK(d.source_calls==1&&!d.palette_calls);d.pending=false;
                if(part.x()>0||part.x()+part.width()<16){
                    scene.count=1;scene.sprites[0].zoom_x=15;
                    scene.sprites[0].x=part.x()>0?312-part.x():8-part.x()-part.width();
                    d.source_calls=0;
                    CHECK(video.prepare(scene,assets,zoom.data(),vio,0x20000)==ObjectReady::ready);
                    CHECK(!d.source_calls);
                }
                std::puts("Repeated visible instances share bank and palette resolutions; pending bank requested once");
                break;
            }
            scene.count=original_count;scene.sprites[0]=first;scene.sprites[1]=second;
        }
    }
    CHECK(!use_columns||total_column_dma);
    std::puts("Logical scene -> ready sources -> real BL616 matrices and HUD -> DL/RAM_G passed; independent image and RTL checks required");
}
