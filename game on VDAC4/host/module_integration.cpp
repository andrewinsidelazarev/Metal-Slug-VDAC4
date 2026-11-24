// SPDX-License-Identifier: MIT
// Runs the unmodified ESP application/game/video sources against a fake public
// SDK. DAT requests pass asynchronously through the real command callbacks.
#include "port.h"
#include "splash.h"
#include "module_order.h"
#include "zifi/zm_cache.hpp"
#include "zifi/elf_image.hpp"
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
extern "C" int ms_module_entry(int,char**);
extern "C" {const uint8_t* bus_wram(void);}
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"integration line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
struct Signal {std::mutex mutex;std::condition_variable cv;bool set=false;};
struct FlashStorage : zifi::ZmStorage {
    std::map<std::string,std::vector<uint8_t>> files;
    bool read(const char* name,uint8_t* out,size_t count) override {
        auto found=files.find(name);if(found==files.end()||found->second.size()!=count)return false;
        std::memcpy(out,found->second.data(),count);return true;
    }
    bool write(const char* name,const uint8_t* data,size_t count) override {files[name].assign(data,data+count);return true;}
    bool remove(const char* name) override {return files.erase(name)!=0;}
    size_t capacityBytes() override {return 1536*1024;} // Tight firmware/emulator flash budget.
};
struct Fixture {
    zm_core_t core{};const zm_app_t* app=nullptr;
    std::mutex resources,events_lock;
    std::map<void*,size_t> allocations;
    std::vector<std::unique_ptr<std::mutex>> mutexes;
    std::vector<std::unique_ptr<Signal>> signals;
    std::vector<std::thread> tasks;
    std::deque<std::vector<uint8_t>> events;
    FlashStorage storage;
    zifi::ZmCache cache{storage};
    std::vector<uint8_t> dat,ram=std::vector<uint8_t>(3*1024*1024),dl=std::vector<uint8_t>(8192);
    std::vector<uint8_t> last_reply;
    using Range=std::pair<uint32_t,unsigned>;
    std::vector<Range> pending_resources,front_resources,older_resources;
    void check_write(uint32_t at,unsigned bytes){
        CHECK(at<=ram.size()&&bytes<=ram.size()-at);
        for(const auto* ranges:{&pending_resources,&front_resources,&older_resources})for(auto r:*ranges)CHECK(!(at<r.first+r.second&&r.first<at+bytes));
    }
    std::chrono::steady_clock::time_point began=std::chrono::steady_clock::now();
    std::atomic<unsigned> pictures{0},audio{0};
    unsigned dl_bytes=0,front=0,older=3,write_bank=3,reads=0;
    size_t live=0,peak=0;bool done=false;uint8_t reply_code=0;
    static constexpr unsigned internal_budget=20*1024;
    unsigned internal_stack_live=0,internal_stack_peak=0,task_calls=0;
    static Fixture* self;
    static void* alloc(size_t n,uint32_t) {void* p=std::calloc(1,n);CHECK(p);auto& f=*self;std::lock_guard<std::mutex> lock(f.resources);f.allocations[p]=n;f.live+=n;f.peak=std::max(f.peak,f.live);return p;}
    static void free(void* p) {if(!p)return;auto& f=*self;std::lock_guard<std::mutex> lock(f.resources);auto it=f.allocations.find(p);CHECK(it!=f.allocations.end());f.live-=it->second;f.allocations.erase(it);std::free(p);}
    static uint32_t millis() {return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-self->began).count());}
    static void delay(uint32_t n) {std::this_thread::sleep_for(std::chrono::milliseconds(n));}
    static void log(const char* fmt,...) {va_list args;va_start(args,fmt);std::vprintf(fmt,args);std::puts("");va_end(args);std::fflush(stdout);}
    static int task(zm_task_fn fn,void* p,uint32_t stack,uint8_t,int8_t cpu) {
        auto& f=*self;std::lock_guard<std::mutex> lock(f.resources);
        CHECK(!(stack&ZM_TASK_STACK_PSRAM)); // Flash-capable app task and ordinary internal cleanup.
        CHECK(cpu==((f.task_calls==0||f.task_calls==3)?1:0)); // Renderer/audio on CPU1, logic/SD on CPU0.
        if(stack>internal_budget-f.internal_stack_live)return ZM_NO_MEMORY;
        f.internal_stack_live+=stack;f.internal_stack_peak=std::max(f.internal_stack_peak,f.internal_stack_live);++f.task_calls;
        f.tasks.emplace_back([=]{fn(p);std::lock_guard<std::mutex> finished(self->resources);self->internal_stack_live-=stack;});return ZM_OK;
    }
    static void* mutex() {std::lock_guard<std::mutex> lock(self->resources);self->mutexes.emplace_back(new std::mutex);return self->mutexes.back().get();}
    static void lock(void* p) {static_cast<std::mutex*>(p)->lock();}
    static void unlock(void* p) {static_cast<std::mutex*>(p)->unlock();}
    static void* signal() {std::lock_guard<std::mutex> lock(self->resources);self->signals.emplace_back(new Signal);return self->signals.back().get();}
    static void give(void* p) {auto& s=*static_cast<Signal*>(p);std::lock_guard<std::mutex> guard(s.mutex);s.set=true;s.cv.notify_one();}
    static int wait(void* p,uint32_t n) {auto& s=*static_cast<Signal*>(p);std::unique_lock<std::mutex> guard(s.mutex);if(!s.cv.wait_for(guard,std::chrono::milliseconds(n),[&]{return s.set;}))return ZM_TIMEOUT;s.set=false;return ZM_OK;}
    static int event(uint8_t code,const void* p,uint16_t n,uint32_t) {
        if(code==0xe7){const auto* b=static_cast<const uint8_t*>(p);CHECK(n&&b[0]&&b[0]<=128&&n==1+b[0]*6);
            for(unsigned i=0;i<b[0];++i){const auto* r=b+1+i*6;uint32_t at=r[0]|uint32_t(r[1])<<8|uint32_t(r[2])<<16|uint32_t(r[3])<<24;unsigned len=r[4]|unsigned(r[5])<<8;CHECK(len&&uint64_t(at)+len<=self->dat.size());}
            return ZM_OK;
        }
        CHECK(code==0xe4&&n==8);std::lock_guard<std::mutex> lock(self->events_lock);self->events.emplace_back(static_cast<const uint8_t*>(p),static_cast<const uint8_t*>(p)+n);return ZM_OK;
    }
    static int reply(uint8_t code,const void* p,uint16_t n) {self->reply_code=code;self->last_reply.assign(static_cast<const uint8_t*>(p),static_cast<const uint8_t*>(p)+n);return ZM_OK;}
    static int pcm_open(const zm_pcm_format_t* f) {CHECK(f->rate==44100&&f->channels==2);return ZM_OK;}
    static int pcm_write(const float* p,uint32_t n) {for(unsigned i=0;i<n*2;++i)CHECK(p[i]>=-1&&p[i]<=1);self->audio+=n;return int(n);}
    static void noop() {}static void pause(int) {}
    static void app_done() {self->done=true;}
    static int ft_open(uint32_t) {CHECK(false);return ZM_ERROR;} // Firmware would reset the visible DL bank.
    uint32_t ft_cfg=1,swap_until=0,first_swap_until=0;
    uint32_t cmd_read=0,cmd_write=0,cmd_ring[1024]{};
    static int ft_read(uint32_t at,uint32_t* p) {
        CHECK(self->ft_cfg&4);
        switch(at) {
        case 0x3020f8:*p=self->cmd_read;break;case 0x3020fc:*p=self->cmd_write;break;
        case 0x302000:*p=0x7c;break;case 0x302034:*p=1024;break;case 0x302048:*p=768;break;case 0x302070:*p=1;break;
        case 0x302054:*p=int32_t(self->swap_until-millis())>0?2:0;break;default:CHECK(false);
        }return ZM_OK;
    }
    static void save(const char* name,const std::vector<uint8_t>& bytes,unsigned count=0) {std::ofstream out(name,std::ios::binary);out.write(reinterpret_cast<const char*>(bytes.data()),count?count:bytes.size());CHECK(bool(out));}
    static int ft_write(uint32_t at,const uint32_t* data,uint32_t words) {
        auto& f=*self;unsigned bytes=words*4;
        CHECK((f.ft_cfg&5)==5);
        if(at>=0x308000&&at<0x309000) {
            CHECK(at+bytes<=0x309000);std::memcpy(reinterpret_cast<uint8_t*>(f.cmd_ring)+at-0x308000,data,bytes);return ZM_OK;
        }
        if(at==0x3020fc) {
            CHECK(words==1&&!(*data&3)&&*data<4096);f.cmd_write=*data;
            while(f.cmd_write!=f.cmd_read) {
                unsigned p=f.cmd_read/4,op=f.cmd_ring[p],need=op==0xffffff1d?4:op==0xffffff1e?3:1;
                if(((f.cmd_write-f.cmd_read)&4095)<need*4)break;
                if(op==0xffffff00)f.dl_bytes=0;
                else if(op==0xffffff01){uint32_t swap=2;CHECK(ft_write(0x302054,&swap,1)==ZM_OK);}
                else if(op==0xffffff1d){
                    unsigned to=f.cmd_ring[(p+1)&1023],from=f.cmd_ring[(p+2)&1023],count=f.cmd_ring[(p+3)&1023];
                    CHECK(to+count<=f.ram.size()&&from+count<=f.ram.size());unsigned bank=to/0x100000;f.check_write(to,count);
                    std::memmove(f.ram.data()+to,f.ram.data()+from,count);f.write_bank=bank;
                }else if(op==0xffffff1e){unsigned from=f.cmd_ring[(p+1)&1023],count=f.cmd_ring[(p+2)&1023];CHECK(from+count<=f.ram.size()&&!(count&3));
                    CHECK(ft_write(0x300000+f.dl_bytes,reinterpret_cast<const uint32_t*>(f.ram.data()+from),count/4)==ZM_OK);
                }else{CHECK((op&0xffffff00)!=0xffffff00);CHECK(ft_write(0x300000+f.dl_bytes,&op,1)==ZM_OK);}
                f.cmd_read=(f.cmd_read+need*4)&4095;
            }
            return ZM_OK;
        }
        if(at<0x300000) {
            unsigned bank=at/0x100000;f.check_write(at,bytes);f.write_bank=bank;std::memcpy(f.ram.data()+at,data,bytes);
        } else if(at>=0x300000&&at<0x302000) {
            unsigned offset=at-0x300000;CHECK(offset+bytes<=8192);if(!offset)f.dl_bytes=0;
            std::memcpy(f.dl.data()+offset,data,bytes);f.dl_bytes=std::max(f.dl_bytes,offset+bytes);
        } else {
            CHECK(at==0x302054&&words==1&&(*data==1||*data==2));
            f.swap_until=millis()+17;
            if(f.dl_bytes!=sizeof(MS_SPLASH_DL)) {
                for(unsigned i=0;i<f.dl_bytes/4;++i) {uint32_t word=0;std::memcpy(&word,f.dl.data()+i*4,4);if(word>>24==1){f.write_bank=(word&0x3fffff)/0x100000;break;}}
                CHECK(f.write_bank<3);f.older=f.front;f.front=f.write_bank;
                f.older_resources=f.front_resources;f.front_resources=f.pending_resources;
                unsigned number=++f.pictures;
                if(number==1) {f.first_swap_until=f.swap_until;save("build/integration/title.ramg",f.ram);save("build/integration/title.dl",f.dl,f.dl_bytes);}
            }
        }
        return ZM_OK;
    }
    static int link_read(uint32_t at,uint32_t* p,uint32_t n) {CHECK(at==0x5c&&n==1);unsigned c=self->ft_cfg;*p=((c&1)?1u<<27:0)|((c&2)?1u<<13:0)|((c&4)?1u<<12:0);return ZM_OK;}
    static int link_write(uint32_t at,const uint32_t* p,uint32_t n) {CHECK(at==0x5c&&n==1&&(*p==5||*p==1));self->ft_cfg=*p;return ZM_OK;}
    static int media(uint8_t first,uint8_t last) {CHECK(first==0x31&&last==0x31);return ZM_OK;}
    static int module_open(const char* name,void* arg1,void* arg2,void** handle,int* result) {
        auto* cached=self->cache.find(name);if(!cached)return ZM_NOT_FOUND;
        std::vector<uint8_t> image(cached->size);
        if(!self->cache.read(name,image.data(),unsigned(image.size())))return ZM_NOT_FOUND;
        if(const char* problem=zifi::elfImageProblem(image.data(),image.size())) {log("ELF rejected: %s",problem);return ZM_ERROR;}
        delay(15); // Several command polls must remain idempotent during relocation.
        std::string file="build/native/Release/"+std::string(name,7)+".dll";
        HMODULE dll=LoadLibraryA(file.c_str());CHECK(dll);
        auto entry=reinterpret_cast<int(*)(int,char**)>(GetProcAddress(dll,"main"));CHECK(entry);
        char* args[]={const_cast<char*>(name),static_cast<char*>(arg1),static_cast<char*>(arg2),nullptr};
        *handle=dll;*result=entry(3,args);return ZM_OK;
    }
    static void module_close(void* p) {CHECK(FreeLibrary(static_cast<HMODULE>(p)));}
    Fixture() {
        self=this;core.size=sizeof core;core.abi_major=1;core.abi_minor=13;
        core.alloc=alloc;core.free=free;core.log=log;core.millis=millis;core.delay=delay;core.task_start=task;
        core.mutex_create=mutex;core.mutex_lock=lock;core.mutex_unlock=unlock;core.signal_create=signal;core.signal_give=give;core.signal_wait=wait;
        core.event=event;core.reply=reply;core.pcm_open=pcm_open;core.pcm_write=pcm_write;core.pcm_pause=pause;core.pcm_flush=noop;core.pcm_close=noop;
        core.ft_open=ft_open;core.ft_close=noop;core.ft_read=ft_read;core.ft_write=ft_write;core.link_read=link_read;core.link_write=link_write;core.link_media=media;
        core.module_open=module_open;core.module_close=module_close;core.app_done=app_done;
        std::ifstream input("build/assets/MSLUG.DAT",std::ios::binary);CHECK(input);dat.assign(std::istreambuf_iterator<char>(input),{});
        char* args[]={nullptr,nullptr,reinterpret_cast<char*>(&app),nullptr};CHECK(ms_module_entry(3,args)==1&&app);
    }
    void serve(bool cancelled=false) {
        std::vector<uint8_t> request;
        {std::lock_guard<std::mutex> guard(events_lock);if(events.empty())return;request=events.front();events.pop_front();}
        unsigned count=request[6]|unsigned(request[7])<<8;
        uint32_t offset=request[2]|uint32_t(request[3])<<8|uint32_t(request[4])<<16|uint32_t(request[5])<<24;
        CHECK(offset+count<=dat.size());++reads;
        for(unsigned at=0;at<count;) {
            unsigned n=std::min(7680u,count-at),header=count>1016?6:4;
            std::vector<uint8_t> packet(header+n);packet[0]=request[0];packet[1]=request[1];
            if(header==6) {packet[2]=uint8_t(at);packet[3]=uint8_t(at>>8);}
            packet[header-2]=uint8_t(n);packet[header-1]=uint8_t(n>>8);std::memcpy(packet.data()+header,dat.data()+offset+at,n);
            CHECK(app->command(header==6?0x31:0x71,packet.data(),uint16_t(packet.size()))==ZM_OK);at+=n;
        }
        CHECK(reply_code==0xf1&&last_reply.size()==1&&last_reply[0]==(cancelled?0:1));
    }
    unsigned status() {CHECK(app->command(0x73,nullptr,0)==ZM_OK);CHECK(reply_code==0xf3&&last_reply.size()>=6);if(last_reply[0]==255)std::fprintf(stderr,"Module error: %s\n",last_reply.data()+6);if(last_reply[0]==2)CHECK(pictures>0&&int32_t(millis()-first_swap_until)>=0);return last_reply[0];}
    void upload(const char* name,bool active) {
        std::string path="build/esp/"+std::string(name);
        if(!std::strcmp(name,"MSLUG.ELF"))path="build/esp/mslug.app.elf";
        std::ifstream input(path,std::ios::binary);CHECK(input);
        std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(input),{});
        CHECK(!zifi::elfImageProblem(bytes.data(),bytes.size()));
        CHECK(cache.store(name,1,bytes.data(),unsigned(bytes.size()),active?"MSLUG.ELF":nullptr));
    }
    void reproduce_old_boot() {
        for(unsigned i=0;i<4;++i) {char name[]="MSCODE0.ELF";name[6]=char('0'+i);upload(name,false);}
        upload("MSLUG.ELF",false);
        CHECK(!cache.find("MSCODE0.ELF"));
        std::puts("Reproduced old NATIVE MODULE LOAD: CODE0 evicted from 1536 KiB flash cache");
    }
    void run(unsigned duration) {
        static unsigned run=0;
        pictures=audio=0;front=0;older=3;write_bank=3;done=false;
        pending_resources.clear();older_resources.clear();front_resources={{0,0x100000}};
        CHECK(!internal_stack_live);internal_stack_peak=task_calls=0;
        upload("MSLUG.ELF",false);
        CHECK(app->start(&core)==ZM_OK);
        constexpr unsigned order[]={MS_MODULE_BOOT_ORDER};
        for(uint8_t i=0;i<4;++i) {
            char name[]="MSCODE0.ELF";name[6]=char('0'+order[i]);upload(name,true);
            uint32_t began=millis();
            do {
                CHECK(app->command(0x78,&i,1)==ZM_OK&&reply_code==0xf8&&last_reply.size()==1);
                if(last_reply[0]==255) {status();CHECK(false);}
                if(last_reply[0]==1)break;
                CHECK(last_reply[0]==0&&millis()-began<10000);delay(1);
            } while(true);
        }
        CHECK(cache.find("MSLUG.ELF")&&!cache.find("MSCODE0.ELF"));
        std::puts("Sequential module boot: four relocated modules, only current ELF in flash");
        uint8_t config[14]={};uint32_t size=uint32_t(dat.size());for(unsigned i=0;i<4;++i)config[i]=uint8_t(size>>(i*8));std::memcpy(config+4,"MSLUG.DAT",10);
        CHECK(app->command(0x70,config,sizeof config)==ZM_OK&&last_reply[0]==1);
        uint32_t start=millis(),playing=0,last_keys=0,last_progress=0;unsigned phase=0;bool grenade_sent=false;
        while(millis()-start<60000) {
            serve();uint32_t now=millis();
            if(now-start-last_progress>=10000){last_progress=now-start;log("Integration progress phase=%u frames=%u pictures=%u PC=%06X",phase,ms_frames.load(),pictures.load(),unsigned(ms_boot_pc()));}
            if(now-last_keys>=20) {
                last_keys=now;uint8_t keys[2]={0,0};
                if(playing) {keys[0]=1;if((now-playing)%400<200)keys[0]|=16;if(now-playing>7000&&now-playing<7500)keys[0]|=32;}
                CHECK(app->command(0x75,keys,1)==ZM_OK);
                if(playing&&!grenade_sent&&now-playing>9000) {
                    uint8_t grenade[]={keys[0],0x3a,0xf0,0x3a};CHECK(app->command(0x75,grenade,sizeof grenade)==ZM_OK);grenade_sent=true;
                }
                phase=status();CHECK(phase!=255&&phase!=3);
                if(phase==2&&!playing) {playing=now;std::puts("Integration: title presented; sending Start/fire");}
                // A cold HQ frame can outlive the short reload smoke interval.
                // Wait for its actual swaps and PCM, within the same 60s limit.
                if(playing&&now-playing>duration&&pictures>2&&audio>0)break;
            }
            delay(1);
        }
        CHECK(playing&&pictures>2&&audio>0);
        // A PS/2 M make/break is transported through the real input handler.
        uint8_t grenade[]={17,0x3a,0xf0,0x3a};CHECK(app->command(0x75,grenade,sizeof grenade)==ZM_OK);
        // Leave an actual E4 unanswered when F12 arrives. Cancellation must
        // revoke its destination; its queued late packets are NAKed before
        // the next app instance is started, not mistaken for new transfers.
        uint32_t pending_at=millis();bool pending=false;
        do {{std::lock_guard<std::mutex> guard(events_lock);pending=!events.empty();}
            if(!pending)delay(1);
        }while(!pending&&millis()-pending_at<2000);
        CHECK(pending);
        uint8_t exit[]={0,0x07};CHECK(app->command(0x75,exit,sizeof exit)==ZM_OK);
        app->stop();for(auto& thread:tasks)thread.join();tasks.clear();CHECK(status()==3&&done);
        unsigned cancelled=0;
        for(;;){{std::lock_guard<std::mutex> guard(events_lock);if(events.empty())break;}
            serve(true);++cancelled;
        }
        CHECK(cancelled>0);std::printf("Cancelled E4: %u queued requests rejected after F12\n",cancelled);
        CHECK(!internal_stack_live&&task_calls==4&&internal_stack_peak<=internal_budget&&ft_cfg==1);
        std::printf("Internal task stack budget: peak %u/%u bytes, %u tasks\n",internal_stack_peak,internal_budget,task_calls);
        if(!run) {save("build/integration/game.ramg",ram);save("build/integration/game.dl",dl,dl_bytes);}
        std::printf("BIOS after stop: mode=%u P1=%u\n",bus_wram()[0xfdaf],bus_wram()[0xfdb6]);
        if(!run)CHECK(bus_wram()[0xfdaf]==2&&bus_wram()[0xfdb6]==1);
        ++run;
        std::printf("Integration passed: frames=%u pictures=%u PCM=%u reads=%u peak tracked=%zu\n",ms_frames.load(),pictures.load(),audio.load(),reads,peak);
        {std::lock_guard<std::mutex> guard(resources);for(auto pair:allocations)std::free(pair.first);allocations.clear();live=0;mutexes.clear();signals.clear();}
    }
};
Fixture* Fixture::self;
extern "C" void ms_test_gpu_frame(){Fixture::self->pending_resources.clear();}
extern "C" void ms_test_gpu_resource(uint32_t at,unsigned bytes){auto& r=Fixture::self->pending_resources;Fixture::Range range{at,bytes};if(std::find(r.begin(),r.end(),range)==r.end())r.push_back(range);}
bool ms_cpp_open() {return true;}unsigned ms_cpp_used() {return 0;} // Host C++ allocator; separate YM arena probe.
int main() {std::filesystem::create_directories("build/integration");Fixture fixture;fixture.reproduce_old_boot();fixture.run(20000);fixture.run(1000);}
