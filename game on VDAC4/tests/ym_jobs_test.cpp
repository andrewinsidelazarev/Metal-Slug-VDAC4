#include "port.h"
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
const zm_core_t* ms_core;
mslug::Vdac4AssetWorker ms_assets;
void ms_error(const char* text){std::fprintf(stderr,"%s\n",text);std::abort();}
extern "C" uint8_t ms_vrom_read8(uint32_t address){return uint8_t(address*17+(address>>8));}
extern "C" {
void ym2610_init(const uint8_t* const*,const size_t*,int);
void ym2610_shutdown();void ym2610_reset();void ym2610_write(int,uint8_t);
uint8_t ym2610_read(int);void ym2610_generate(int16_t*,size_t);void ym2610_fence();
}
struct Signal {std::mutex mutex;std::condition_variable changed;bool set=false;};
Signal complete;
void* signal_create(){return &complete;}
void signal_give(void*){std::lock_guard<std::mutex> lock(complete.mutex);complete.set=true;complete.changed.notify_one();}
int signal_wait(void*,uint32_t ms){std::unique_lock<std::mutex> lock(complete.mutex);if(!complete.changed.wait_for(lock,std::chrono::milliseconds(ms),[]{return complete.set;}))return ZM_TIMEOUT;complete.set=false;return ZM_OK;}
void write_reg(unsigned reg,unsigned value){ym2610_write(0,uint8_t(reg));ym2610_write(1,uint8_t(value));}
std::vector<int16_t> run(bool asynchronous,std::vector<uint8_t>& status) {
    ym2610_init(nullptr,nullptr,0);std::atomic<bool> consume{true};std::thread worker;
    if(asynchronous) {
        if(!ms_audio_parallel())std::abort();
        worker=std::thread([&]{std::this_thread::sleep_for(std::chrono::milliseconds(5));while(consume.load()){if(!ms_audio_worker(nullptr))std::this_thread::yield();}});
    }
    // Force several ring wraps/full conditions before starting an audible SSG.
    for(unsigned i=0;i<2000;++i)write_reg(0x40+i%32,i);
    write_reg(7,0x3e);write_reg(8,15);write_reg(0,20);write_reg(1,0);
    std::vector<int16_t> pcm(2000*97*2);unsigned at=0;
    for(unsigned n=0;n<2000;++n) {
        unsigned count=1+n%97;
        if(n==1000){ym2610_reset();write_reg(7,0x3e);write_reg(8,15);}
        write_reg(0,20+n%31);ym2610_generate(pcm.data()+at*2,count);at+=count;
        if(n%17==0)status.push_back(ym2610_read(2));
    }
    ym2610_fence();pcm.resize(at*2);ym2610_shutdown();consume=false;
    if(worker.joinable())worker.join();return pcm;
}
int main() {
    zm_core_t core{};core.signal_create=signal_create;core.signal_wait=signal_wait;core.signal_give=signal_give;ms_core=&core;
    std::vector<uint8_t> status_a,status_b;auto a=run(false,status_a),b=run(true,status_b);
    if(a!=b||status_a!=status_b){std::fprintf(stderr,"Asynchronous YM trace mismatch\n");return 1;}
    bool audible=false;for(auto x:a)audible|=x!=0;if(!audible)return 2;
    std::printf("YM CPU0/CPU1: %zu stereo samples bit-exact; %zu EOS barriers, resets and queue wraps passed\n",a.size()/2,status_a.size());
}
