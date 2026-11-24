// SPDX-License-Identifier: MIT
#include "file_channel.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
using namespace mslug;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::exit(1); } } while(0)
struct Signal { std::mutex mutex; std::condition_variable cv; bool set=false; };
struct Mock {
    enum Mode { normal, invalid_first, cancel_now, no_reply, send_failure, hold } mode=normal;
    std::vector<std::unique_ptr<std::mutex>> mutexes;
    std::vector<std::unique_ptr<Signal>> signals;
    FileChannel* channel=nullptr;
    zm_core_t core{};
    std::atomic<unsigned> ms{0};
    unsigned events=0, replies=0, rejects=0;
    std::vector<std::pair<uint32_t,unsigned>> log; // (смещение, байт) каждого запроса E4
    std::mutex gate; std::condition_variable cv; bool entered=false;
    void* graphics_mutex=nullptr;std::atomic<unsigned> graphics_locks{0};std::atomic<bool> graphics_held{false};
    static Mock* self;
    static void* new_mutex() { self->mutexes.emplace_back(new std::mutex); return self->mutexes.back().get(); }
    static void lock(void* p) {
        if(p==self->graphics_mutex)++self->graphics_locks;
        static_cast<std::mutex*>(p)->lock();
        if(p==self->graphics_mutex)self->graphics_held=true;
    }
    static void unlock(void* p) {
        if(p==self->graphics_mutex)self->graphics_held=false;
        static_cast<std::mutex*>(p)->unlock();
    }
    static void* new_signal() { self->signals.emplace_back(new Signal); return self->signals.back().get(); }
    static void give(void* p) { auto& s=*static_cast<Signal*>(p); std::lock_guard<std::mutex> g(s.mutex); s.set=true;s.cv.notify_one(); }
    static int wait(void* p,uint32_t timeout) {
        auto& s=*static_cast<Signal*>(p); std::unique_lock<std::mutex> g(s.mutex);
        if(self->mode==no_reply) { self->ms+=10001; return ZM_TIMEOUT; }
        if(!s.cv.wait_for(g,std::chrono::milliseconds(timeout),[&]{return s.set;})) return ZM_TIMEOUT;
        s.set=false; return ZM_OK;
    }
    static uint32_t millis() { return self->ms.load(); }
    static int reply(uint8_t code,const void* data,uint16_t size) {
        CHECK((code==0xf1||code==0xf7) && size==1); ++self->replies;
        if(!*static_cast<const uint8_t*>(data)) ++self->rejects;
        return ZM_OK;
    }
    static int event(uint8_t code,const void* data,uint16_t size,uint32_t) {
        if(code==0xe6&&size==8){
            auto& m=*self;const auto* p=static_cast<const uint8_t*>(data);
            CHECK(size==8&&p[6]==0&&p[7]==64&&!m.graphics_held);++m.events;
            uint8_t reply[3]={p[0],p[1],0};return m.channel->graphics_reply(reply,3);
        }
        if(code==0xe6){auto& m=*self;CHECK(size==12);++m.events;const auto* p=static_cast<const uint8_t*>(data);
            if(m.graphics_mutex)CHECK(m.graphics_held);
            uint32_t offset=p[2]|uint32_t(p[3])<<8|uint32_t(p[4])<<16|uint32_t(p[5])<<24;
            unsigned count=p[10]|unsigned(p[11])<<8;CHECK(!(offset&511)&&count&&!(count&511));m.log.emplace_back(offset,count);
            if(m.mode==send_failure)return ZM_ERROR;
            if(m.mode==cancel_now){m.channel->cancel();return ZM_OK;}
            if(m.mode==no_reply)return ZM_OK;
            if(m.mode==hold){std::lock_guard<std::mutex> g(m.gate);m.entered=true;m.cv.notify_one();return ZM_OK;}
            uint8_t reply[3]={p[0],p[1],0};
            if(m.mode==invalid_first){++reply[0];CHECK(m.channel->graphics_reply(reply,3)==ZM_OK);--reply[0];}
            return m.channel->graphics_reply(reply,3);
        }
        CHECK(code==0xe4 && size==8); auto& m=*self;
        // Every completed transfer acknowledges before another request appears.
        if(m.mode==normal && m.events) CHECK(m.replies==m.events);
        ++m.events; const auto* p=static_cast<const uint8_t*>(data);
        unsigned id=p[0]|unsigned(p[1])<<8, count=p[6]|unsigned(p[7])<<8;
        CHECK(count<=32768); // Z80 ServeRead принимает E4 до 32768 байт
        uint32_t offset=p[2]|uint32_t(p[3])<<8|uint32_t(p[4])<<16|uint32_t(p[5])<<24;
        m.log.emplace_back(offset,count);
        if(m.mode==send_failure) return ZM_ERROR;
        if(m.mode==cancel_now) { m.channel->cancel(); return ZM_OK; }
        if(m.mode==no_reply) return ZM_OK;
        if(m.mode==hold) { std::lock_guard<std::mutex> g(m.gate);m.entered=true;m.cv.notify_one();return ZM_OK; }
        unsigned header=count>1016?6:4;
        auto packet=[&](unsigned at,unsigned length,unsigned sequence) {
            std::vector<uint8_t> b(header+length);
            b[0]=sequence;b[1]=sequence>>8;
            if(header==6) { b[2]=at;b[3]=at>>8; }
            b[header-2]=length;b[header-1]=length>>8;
            for(unsigned i=0;i<length;++i) b[header+i]=uint8_t(offset+at+i);
            return b;
        };
        if(m.mode==invalid_first) {
            auto wrong=packet(0,32,id+1);CHECK(m.channel->fragment(wrong.data(),uint16_t(wrong.size()))==ZM_OK);
            auto oversized=packet(0,count+1,id);CHECK(m.channel->fragment(oversized.data(),uint16_t(oversized.size()))==ZM_OK);
        }
        for(unsigned at=0;at<count;) {
            unsigned length=header==4?count:std::min(1000u,count-at);
            auto b=packet(at,length,id);
            CHECK(m.channel->fragment(b.data(),uint16_t(b.size()))==ZM_OK);
            if(at==0 && at+length<count) CHECK(m.channel->fragment(b.data(),uint16_t(b.size()))==ZM_OK);
            at+=length;
        }
        return ZM_OK;
    }
    Mock(FileChannel& value) : channel(&value) {
        self=this; core.size=sizeof(core);core.abi_major=1;
        core.mutex_create=new_mutex;core.mutex_lock=lock;core.mutex_unlock=unlock;
        core.signal_create=new_signal;core.signal_give=give;core.signal_wait=wait;
        core.millis=millis;core.event=event;core.reply=reply;
        CHECK(channel->start(&core,1024*1024));
    }
};
Mock* Mock::self=nullptr;
int main() {
    {
        FileChannel channel; Mock m(channel); std::vector<uint8_t> bytes(70002,0x5a);
        CHECK(channel.read(513,bytes.data()+1,70000));CHECK(m.events==3 && m.replies==3); // запросы до 32 КиБ
        CHECK(bytes.front()==0x5a && bytes.back()==0x5a);
        for(unsigned i=0;i<70000;++i) CHECK(bytes[i+1]==uint8_t(513+i));
        CHECK(!channel.read(1024*1024-1,bytes.data(),2));
    }
    {
        FileChannel channel;Mock m(channel);m.mode=Mock::invalid_first;
        uint8_t bytes[514];std::fill_n(bytes,514,0xa5);
        CHECK(channel.read(17,bytes+1,512));CHECK(m.rejects==2);
        CHECK(bytes[0]==0xa5 && bytes[513]==0xa5);
    }
    for(auto mode:{Mock::cancel_now,Mock::send_failure,Mock::no_reply}) {
        FileChannel channel;Mock m(channel);m.mode=mode;uint8_t bytes[2048]={};
        CHECK(!channel.read(0,bytes,sizeof bytes));
    }
    {
        FileChannel channel;Mock m(channel);m.mode=Mock::hold;uint8_t bytes[2048]={};bool result=true;
        std::thread worker([&]{result=channel.read(0,bytes,sizeof bytes);});
        {std::unique_lock<std::mutex> g(m.gate);m.cv.wait(g,[&]{return m.entered;});}
        channel.cancel();worker.join();CHECK(!result);
        uint8_t late[7]={1,0,0,0,1,0,0xff};
        CHECK(channel.fragment(late,sizeof late)==ZM_OK);CHECK(bytes[0]==0 && m.rejects==1);
    }
    {
        // Горячие секторы 2,3,5 лежат подряд в HOT с 512000: чтение 600..3600
        // делится на холодные куски и горячие, соседние после перевода сливаются.
        FileChannel channel;Mock m(channel);static const uint32_t hot[]={2,3,5};channel.hot_map(hot,3,512000);
        std::vector<uint8_t> bytes(3000);CHECK(channel.read(600,bytes.data(),3000));
        const std::vector<std::pair<uint32_t,unsigned>> want{{600,424},{512000,1024},{2048,512},{513024,512},{3072,528}};
        CHECK(m.log==want);CHECK(channel.hot_bytes()==1536&&channel.cold_bytes()==1464);
        for(unsigned i=0;i<3000;++i) CHECK(bytes[i]==uint8_t(600+i)); // HOT кратен 256: те же байты у мока
        m.log.clear();CHECK(channel.read(1024,bytes.data(),1024));CHECK(m.log.size()==1&&m.log[0].first==512000);
    }
    {
        FileChannel channel;Mock m(channel);static const uint32_t hot[]={2,3,5};channel.hot_map(hot,3,512000);
        CHECK(channel.graphics(1024,65536,2048));
        const std::vector<std::pair<uint32_t,unsigned>> want{{512000,1024},{2048,512},{513024,512}};CHECK(m.log==want);
        unsigned n=m.events;CHECK(!channel.graphics(1,0,512)&&!channel.graphics(0,0x2fff00,512)&&!channel.graphics(0,2,512)&&!channel.graphics(0,0,513));CHECK(m.events==n);
    }
    {
        FileChannel channel;Mock m(channel);CHECK(channel.graphics(0,0x10000,32768));
        CHECK(m.log.size()==1&&m.log[0]==std::make_pair(0u,32768u));
        auto s=channel.statistics();CHECK(s.gfx_calls==1&&s.gfx_bytes==32768);
    }
    {
        FileChannel channel;Mock m(channel);std::mutex bus;
        m.graphics_mutex=&bus;channel.graphics_mutex(&bus);
        bus.lock();CHECK(channel.warm_graphics(16384));bus.unlock();
        CHECK(m.graphics_locks==0&&m.events==1&&channel.statistics().warm_calls==1);
        CHECK(!channel.warm_graphics(1)&&!channel.warm_graphics(1024*1024));
        CHECK(channel.graphics(0,0x10000,32768));
        CHECK(m.graphics_locks==1&&!m.graphics_held);
        CHECK(bus.try_lock());bus.unlock();
    }
    for(auto mode:{Mock::cancel_now,Mock::send_failure,Mock::no_reply}){
        FileChannel channel;Mock m(channel);std::mutex bus;
        m.graphics_mutex=&bus;channel.graphics_mutex(&bus);m.mode=mode;
        CHECK(!channel.graphics(0,0x10000,8192));CHECK(!m.graphics_held);
        CHECK(bus.try_lock());bus.unlock();
    }
    {
        // A queued transfer cancelled while BL616 holds RAM_G must not emit E6.
        FileChannel channel;Mock m(channel);std::mutex bus;
        m.graphics_mutex=&bus;channel.graphics_mutex(&bus);bus.lock();bool result=true;
        std::thread worker([&]{result=channel.graphics(0,0x10000,8192);});
        while(!m.graphics_locks.load())std::this_thread::yield();
        channel.cancel();bus.unlock();worker.join();CHECK(!result&&m.events==0&&!m.graphics_held);
    }
    for(auto mode:{Mock::cancel_now,Mock::send_failure,Mock::no_reply}){
        FileChannel channel;Mock m(channel);m.mode=mode;CHECK(!channel.graphics(0,0x10000,4096));}
    {FileChannel channel;Mock m(channel);m.mode=Mock::invalid_first;CHECK(channel.graphics(0,65536,512));CHECK(m.rejects==1);}
    {FileChannel channel;Mock m(channel);m.mode=Mock::hold;bool result=true;
        std::thread worker([&]{result=channel.graphics(0,65536,512);});
        {std::unique_lock<std::mutex> g(m.gate);m.cv.wait(g,[&]{return m.entered;});}
        channel.cancel();worker.join();CHECK(!result);uint8_t late[3]={1,0,0};CHECK(channel.graphics_reply(late,3)==ZM_OK&&m.rejects==1);}
    std::puts("file channel: E4/E6, HOT remap, ACK ordering, bounds, stale replies, timeout and cancellation passed");
}
