#include "ft_native_video.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
extern "C" void ms_video_fault(const char*){CHECK(false);}
using namespace mslug;
struct Fixture {
    std::vector<uint8_t> storage,ram=std::vector<uint8_t>(0x300000);
    std::vector<uint32_t> dl;
    AsyncAssets cache;
    AssetFrame audio{};
    unsigned pumps=0,release_after=0,reads=0,cancel_after=0;
    bool alive=true,fail_read=false;
    Fixture(unsigned blocks):storage(blocks*2048),cache(storage.data(),blocks,16*1024*1024,{this,lock,lock},{this,read}){}
    static void lock(void*){}
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned n){auto& f=*static_cast<Fixture*>(p);++f.reads;
        // Packed C4 pixels vary by source block; FIX is valid P8.
        for(unsigned i=0;i<n;++i)out[i]=at<0x40000?uint8_t((at+i)%16):uint8_t((at/2048+i)*37);
        return !f.fail_read;
    }
    static AssetFrame begin(void* p){return static_cast<Fixture*>(p)->cache.begin_frame();}
    static AssetStatus request(void* p,AssetFrame t,uint32_t b){return static_cast<Fixture*>(p)->cache.request(t,b);}
    static AssetStatus status(void* p,AssetFrame t){return static_cast<Fixture*>(p)->cache.status(t);}
    static const uint8_t* view(void* p,AssetFrame t,uint32_t b){return static_cast<Fixture*>(p)->cache.view(t,b);}
    static void release(void* p,AssetFrame t){CHECK(static_cast<Fixture*>(p)->cache.release_frame(t));}
    static void pump(void* p){auto& f=*static_cast<Fixture*>(p);++f.pumps;CHECK(f.pumps<100000);
        if(f.cancel_after&&f.pumps>=f.cancel_after)f.alive=false;
        if(f.audio.serial&&f.pumps>=f.release_after){CHECK(f.cache.release_frame(f.audio));f.audio={};}
        f.cache.worker_step();
    }
    static bool upload(void* p,uint32_t at,const void* bytes,unsigned n){auto& f=*static_cast<Fixture*>(p);CHECK(at<=f.ram.size()&&n<=f.ram.size()-at);std::memcpy(f.ram.data()+at,bytes,n);return true;}
    static bool yes(void*){return true;}
    static bool running(void* p){return static_cast<Fixture*>(p)->alive;}
    static void service(void*){}
    static bool present(void* p,const uint32_t* words,unsigned n){auto& f=*static_cast<Fixture*>(p);f.dl.assign(words,words+n);return true;}
    VideoAssets assets(){return {this,begin,request,status,view,release};}
    VideoIo io(){return {this,upload,yes,present,pump,service,running,nullptr};}
    void all_tickets_free(){AssetFrame t[3];for(auto& f:t){f=cache.begin_frame();CHECK(f.serial);}CHECK(!cache.begin_frame().serial);for(auto f:t)CHECK(cache.release_frame(f));}
};
int main(int argc,char** argv){
    auto plan=std::make_unique<MsVideoPlan>();ms_plan_begin(plan.get());
    plan->palette_count=16;
    for(unsigned p=0;p<16;++p)for(unsigned i=1;i<16;++i)plan->palettes[p][i]=0xff000000|((p*16+i)*0x010101);
    for(auto& f:plan->fix)for(unsigned p=0;p<16;++p)f.palettes[p]=p;
    plan->strip_count=4;
    for(unsigned c=0;c<4;++c){plan->roots[c]=0;plan->first[c]=plan->last[c]=c;auto& s=plan->strips[c];
        s.next=MS_PLAN_NONE;s.x=32+c*16;s.y=32;s.width=16;s.height=64;
        // 256 distinct input blocks for one composite sprite.
        for(unsigned y=0;y<64;++y){s.rows[y]=(c*64+y)*16;s.row_palettes[y]=0;}
    }
    auto reference=std::make_unique<Fixture>(512);auto v=std::make_unique<FtNativeVideo>();
    CHECK(v->start(reference->io(),reference->assets(),0x100000,0,0));CHECK(v->frame(*plan));CHECK(v->presented());reference->all_tickets_free();v.reset();
    for(unsigned blocks:{1u,4u,128u}){
        auto f=std::make_unique<Fixture>(blocks);v=std::make_unique<FtNativeVideo>();
        CHECK(v->start(f->io(),f->assets(),0x100000,0,0));
        bool ok=v->frame(*plan);
        if(argc==2&&!std::strcmp(argv[1],"--expect-old-failure")){CHECK(!ok&&!std::strcmp(v->error(),"NATIVE ASSET CACHE TOO SMALL"));std::puts("REPRODUCED: NATIVE ASSET CACHE TOO SMALL for one composite sprite");return 0;}
        CHECK(ok&&v->presented());CHECK(f->ram==reference->ram&&f->dl==reference->dl);f->all_tickets_free();
        std::printf("%u source block(s): identical RAM_G and DL, reads=%u pumps=%u\n",blocks,f->reads,f->pumps);
    }
    auto busy=std::make_unique<Fixture>(4);busy->audio=busy->cache.begin_frame();busy->release_after=5;
    for(unsigned i=0;i<4;++i)CHECK(busy->cache.request(busy->audio,7000+i,255)==AssetStatus::pending);
    v=std::make_unique<FtNativeVideo>();CHECK(v->start(busy->io(),busy->assets(),0x100000,0,0));CHECK(v->frame(*plan));
    CHECK(!busy->audio.serial&&busy->ram==reference->ram&&busy->dl==reference->dl);busy->all_tickets_free();
    std::puts("Concurrent audio pins released asynchronously; no lost tickets, exact output");
    for(unsigned fault=0;fault<2;++fault){auto f=std::make_unique<Fixture>(1);f->fail_read=fault==0;f->cancel_after=fault==1?1:0;
        v=std::make_unique<FtNativeVideo>();CHECK(v->start(f->io(),f->assets(),0x100000,0,0));CHECK(!v->frame(*plan));
        CHECK(!v->presented());f->all_tickets_free();std::printf("Injected %s rejected: %s; all tickets released\n",fault?"cancellation":"read error",v->error());
    }
}
