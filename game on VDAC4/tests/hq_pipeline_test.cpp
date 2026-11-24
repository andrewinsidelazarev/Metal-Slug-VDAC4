#include "hq_assets.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <thread>
#include <vector>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"HQ pipeline line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
struct Host {
    std::vector<uint8_t> file;std::atomic<bool> running{true};std::atomic<unsigned> reads{0},memory{0},peak{0};
    std::unique_ptr<mslug::HqAssets> hq=std::make_unique<mslug::HqAssets>();
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned count){auto& h=*static_cast<Host*>(p);CHECK(at<=h.file.size()&&count<=h.file.size()-at);++h.reads;std::this_thread::sleep_for(std::chrono::microseconds(10));std::memcpy(out,h.file.data()+at,count);return true;}
    static void* allocate(void* p,unsigned bytes){auto& h=*static_cast<Host*>(p);unsigned n=h.memory.fetch_add(bytes)+bytes;CHECK(n<=288*1024);if(n>h.peak)h.peak=n;auto* raw=static_cast<unsigned*>(std::malloc(bytes+sizeof(unsigned)));CHECK(raw);*raw=bytes;return raw+1;}
    static void release(void* p,void* data){auto* raw=static_cast<unsigned*>(data)-1;static_cast<Host*>(p)->memory.fetch_sub(*raw);std::free(raw);}
    static bool alive(void* p){return static_cast<Host*>(p)->running;}
    static void pump(void*){std::this_thread::yield();}
    static void verify(unsigned code,const uint16_t* pixels){CHECK(pixels);uint32_t state=0x9e3779b9u^(code*0x45d9f3bu);for(unsigned i=0;i<1120;++i){state^=state<<13;state^=state>>17;state^=state<<5;CHECK(pixels[i]==uint16_t(state));}}
};
int main(){
    Host h;std::ifstream in("build/native/fixtures/hq-stress.dat",std::ios::binary);CHECK(in);h.file={std::istreambuf_iterator<char>(in),{}};
    mslug::VideoIo io{};io.context=&h;io.alive=Host::alive;io.pump=Host::pump;io.allocate=Host::allocate;io.deallocate=Host::release;
    CHECK(h.hq->start({&h,Host::read},{},io,0,unsigned(h.file.size())));
    std::thread worker([&]{while(h.running){if(!h.hq->worker_step())std::this_thread::yield();}});
    for(unsigned frame=0;frame<3;++frame){
        h.hq->begin_component();
        for(unsigned pass=0;pass<2;++pass)for(unsigned i=0;i<768;++i){unsigned g=pass?767-i:i;for(unsigned cell=0;cell<3;++cell)CHECK(h.hq->require(0,g*16+cell,pass*768+i));}
        CHECK(h.hq->prefetch());
        for(unsigned pass=0;pass<2;++pass)for(unsigned i=0;i<768;++i){unsigned g=pass?767-i:i;h.hq->advance(pass*768+i);for(unsigned cell=0;cell<3;++cell)Host::verify(g*16+(cell==2?0:cell),h.hq->cell(0,g*16+cell));}
        CHECK(h.hq->finish());
    }
    // An interrupted outstanding batch must join without waiting for its data.
    h.hq->begin_component();for(unsigned g=0;g<768;++g)CHECK(h.hq->require(0,g*16,g));CHECK(h.hq->prefetch());
    h.running=false;CHECK(!h.hq->finish());worker.join();h.hq.reset();CHECK(h.memory==0);
    std::printf("HQ pipeline passed: 768 groups, 13824 verified recipes including backward aliases, forward/reverse demand preemption, bounded %u-byte cache, cancellation; reads=%u\n",unsigned(h.peak),unsigned(h.reads));
}
