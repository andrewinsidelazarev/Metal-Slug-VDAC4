#include "ft_hq_video.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Palette test line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
extern "C" void ms_video_fault(const char*){std::abort();}
using namespace mslug;
static unsigned test_format=16;
struct Host {
    FtHqVideo video;std::vector<uint8_t> file,ram=std::vector<uint8_t>(3*1024*1024);std::vector<uint32_t> dl;
    using Range=std::pair<uint32_t,unsigned>;
    std::vector<Range> pending,front{{0,0x100000}},older;
    bool allow_reads=true;unsigned reads=0,uploads=0;
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned n){auto& h=*static_cast<Host*>(p);CHECK(h.allow_reads&&at<=h.file.size()&&n<=h.file.size()-at);++h.reads;std::memcpy(out,h.file.data()+at,n);return true;}
    static bool upload(void* p,uint32_t at,const void* data,unsigned n){auto& h=*static_cast<Host*>(p);CHECK(at<=h.ram.size()&&n<=h.ram.size()-at);
        for(auto* list:{&h.pending,&h.front,&h.older})for(auto r:*list)CHECK(!(at<r.first+r.second&&r.first<at+n));
        std::memcpy(h.ram.data()+at,data,n);h.uploads+=n;return true;}
    static bool yes(void*){return true;}static void nothing(void*){}
    static void pump(void* p){CHECK(static_cast<Host*>(p)->video.asset_step());}
    static void begin_frame(void* p){static_cast<Host*>(p)->pending.clear();}
    static void resource(void* p,uint32_t at,unsigned n){static_cast<Host*>(p)->pending.emplace_back(at,n);}
    static AssetFrame begin(void*){return {1};}static AssetStatus request(void*,AssetFrame,uint32_t){return AssetStatus::ready;}
    static AssetStatus status(void*,AssetFrame){return AssetStatus::ready;}static const uint8_t* view(void*,AssetFrame,uint32_t){return nullptr;}
    static void release(void*,AssetFrame){}
    static bool present(void* p,const uint32_t* words,unsigned n){auto& h=*static_cast<Host*>(p);h.dl.assign(words,words+n);h.older=h.front;h.front=h.pending;return true;}
    static bool scene(void* p,const VideoPart* parts,unsigned n){auto& h=*static_cast<Host*>(p);std::vector<uint32_t> dl;
        for(unsigned i=0;i<n;++i){auto& a=parts[i];if(a.source){dl.push_back(0x2b000000|(uint32_t(a.x_q4)&131071));dl.push_back(0x2c000000|(uint32_t(a.y_q4)&131071));
                const auto* w=reinterpret_cast<const uint32_t*>(h.ram.data()+a.source);dl.insert(dl.end(),w,w+a.words);
            }else dl.insert(dl.end(),a.data,a.data+a.words);}
        dl.insert(dl.end(),{0x2b000000,0x2c000000,0});return present(p,dl.data(),unsigned(dl.size()));}
    Host(bool cached){std::ifstream f("build/native/fixtures/palette.dat",std::ios::binary);CHECK(f);file.assign(std::istreambuf_iterator<char>(f),{});
        VideoAssets assets{this,begin,request,status,view,release};VideoIo io{this,upload,yes,present,pump,nothing,yes};io.fence=yes;io.frame_begin=begin_frame;io.resource=resource;io.present_scene=scene;
        CHECK(video.start(io,assets,{this,read},0,unsigned(file.size())));video.palette_cache(cached);video.backdrop_clear(cached);video.palette_format(test_format);}
    void save(const char* name,unsigned index){auto prefix=std::filesystem::path("build/palette-cache")/(std::string(name)+"-"+std::to_string(index));
        if(test_format==15)prefix=prefix.parent_path()/"4444"/prefix.filename();
        std::filesystem::create_directories(prefix.parent_path());std::ofstream a(prefix.string()+".ramg",std::ios::binary);a.write(reinterpret_cast<const char*>(ram.data()),ram.size());
        std::ofstream b(prefix.string()+".dl",std::ios::binary);b.write(reinterpret_cast<const char*>(dl.data()),dl.size()*4);}
};
void colors(MsVideoPlan& p,unsigned phase){for(unsigned a=0;a<2;++a)for(unsigned pen=0;pen<16;++pen){
    unsigned r=(pen*19+a*67+phase*37)&255,g=(pen*43+a*11+phase*29)&255,b=(pen*7+a*71+phase*53)&255;
    p.palettes[a][pen]=!pen||phase==2?0:0xff000000|(r<<16)|(g<<8)|b;}}
void setup(MsVideoPlan& p,unsigned tile=0){p=MsVideoPlan{};p.palette_count=2;p.strip_count=1;
    std::fill(std::begin(p.first),std::end(p.first),uint16_t(MS_PLAN_NONE));std::fill(std::begin(p.last),std::end(p.last),uint16_t(MS_PLAN_NONE));p.first[0]=p.last[0]=0;
    auto& s=p.strips[0];s.next=MS_PLAN_NONE;s.x=80;s.y=21;s.width=16;s.height=16;
    for(unsigned i=0;i<16;++i){s.rows[i]=tile|(i<<17);s.row_palettes[i]=0;}
    for(auto& row:p.fix){for(auto& cell:row.cells)cell=1;for(auto& pal:row.palettes)pal=0;}
    for(auto& c:p.backdrop)c=0xff1a2b3c;
}
int main(int argc,char** argv){
    if(argc==2){CHECK(!std::strcmp(argv[1],"--4444"));test_format=15;}else CHECK(argc==1);
    auto cached=std::make_unique<Host>(true),plain=std::make_unique<Host>(false);auto plan=std::make_unique<MsVideoPlan>();setup(*plan);
    unsigned saved=0;
    uint32_t geometry_source=0;
    auto frame=[&](unsigned phase,bool no_hq=false,bool save=true){colors(*plan,phase);unsigned reads=cached->reads,decodes=cached->video.hq_decodes();cached->allow_reads=!no_hq;
        CHECK(cached->video.frame(*plan));CHECK(plain->video.frame(*plan));if(no_hq)CHECK(cached->reads==reads&&cached->video.hq_decodes()==decodes);
        uint32_t current=0;for(auto word:cached->dl)if(word>>24==1)current=word&0x3fffff;
        if(no_hq)CHECK(current==geometry_source);
        geometry_source=current;
        if(save){cached->save("cached",saved);plain->save("plain",saved++);}};
    frame(0);frame(1);frame(2,true);frame(3,true);
    auto& second=plan->strips[1];second=plan->strips[0];second.x=140;for(auto& pal:second.row_palettes)pal=1;
    plan->first[1]=plan->last[1]=1;plan->strip_count=2;frame(4,true);
    for(unsigned y=8;y<16;++y)plan->strips[0].row_palettes[y]=1;frame(5);
    setup(*plan);for(unsigned phase=0;phase<7;++phase){plan->strips[0].y=uint8_t(21+phase);frame(6+phase);}
    setup(*plan,1);frame(20);frame(21);frame(22);
    for(unsigned i=0;i<180;++i){setup(*plan);auto& s=plan->strips[0];s.width=uint8_t(1+i%16);s.height=uint8_t(1+(i/16)%16);s.y=uint8_t(14+i%7);frame(30+i,false,false);}
    setup(*plan);frame(80);frame(81);frame(82,true);
    for(unsigned mode=0;mode<9;++mode){setup(*plan);plan->strip_count=0;
        std::fill(std::begin(plan->first),std::end(plan->first),uint16_t(MS_PLAN_NONE));
        std::fill(std::begin(plan->last),std::end(plan->last),uint16_t(MS_PLAN_NONE));
        for(unsigned y=0;y<224;++y){uint32_t c=0xff000000u;
            if(mode==1)c=0xffffffffu;
            if(mode==2)c=0xff012080u;
            if(mode==3)c=y<17?0xff123456u:0xffef80ffu;
            if(mode==4)c=0xff000000u|((y/28)*0x203013u);
            if(mode==5)c=0xff000000u|((y/25)*0x10230fu);
            if(mode==6)c=y==223?0xfffefdfcu:0xff040810u;
            if(mode==7)c=0x80123456u;
            if(mode==8)c=0xff000000u|((y%4)*0x223344u);
            plan->backdrop[y]=c;
        }
        frame(90+mode);
    }
    std::printf("Palette cache passed: %u paired captures, transparent-to-visible, two palettes, raster fallback, seven Y phases, overflow and independent eviction\n",saved);
}
