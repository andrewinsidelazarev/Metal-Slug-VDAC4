#include "object_dma.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
using namespace mslug;
#ifndef MS_PACKED_WARM
#define MS_PACKED_WARM 0
#endif
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Object DMA line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
struct Device {
    std::mutex mutex;std::vector<uint8_t> file=std::vector<uint8_t>(1024*1024),ram=std::vector<uint8_t>(0x300000,0x81);
    std::vector<uint32_t> reads,warmed;ObjectDma* cache=nullptr;bool fail=false,interleave=false;unsigned wakes=0,max_slice=0;
    Device(){for(unsigned i=0;i<file.size();++i)file[i]=uint8_t(i*37+(i>>9));}
    static void lock(void* p){static_cast<Device*>(p)->mutex.lock();}static void unlock(void* p){static_cast<Device*>(p)->mutex.unlock();}
    static void wake(void* p){++static_cast<Device*>(p)->wakes;}
    static bool copy(void* p,uint32_t file,uint32_t ram,unsigned n){auto& d=*static_cast<Device*>(p);
        CHECK(!(file&511)&&!(ram&511)&&!(n&511)&&n<=32768);d.max_slice=std::max(d.max_slice,n);d.reads.push_back(file);
        if(d.interleave){d.cache->begin_frame();CHECK(!d.cache->step());uint32_t at=0;
            CHECK(d.cache->request(65536,32768,at)==ObjectReady::pending);}
        if(d.fail)return false;std::memcpy(d.ram.data()+ram,d.file.data()+file,n);return true;}
    ObjectDmaIo io(){return {this,lock,unlock,copy,wake};}
    static bool warm(void* p,uint32_t file){auto& d=*static_cast<Device*>(p);CHECK(!(file&16383));d.warmed.push_back(file);return true;}
};
int main(){
    Device d;ObjectDma cache;d.cache=&cache;CHECK(!cache.start(d.io(),d.file.size(),1,0x300000));
    CHECK(cache.start(d.io(),d.file.size(),0x40000,0x50000));CHECK(!cache.start(d.io(),d.file.size(),0,512));
    uint32_t a=0,b=0;CHECK(cache.hint(0,32768)==ObjectReady::pending);CHECK(cache.request(32768,32768,b)==ObjectReady::pending);
    CHECK(cache.step()&&d.reads.back()==32768);
    for(unsigned n=0;n<3;++n)CHECK(cache.step());CHECK(cache.request(32768,32768,b)==ObjectReady::ready);
    CHECK(!std::memcmp(d.ram.data()+b,d.file.data()+32768,32768));cache.submitted();cache.begin_frame();
    d.interleave=true;for(unsigned n=0;n<4;++n)CHECK(cache.step());d.interleave=false;
    CHECK(cache.request(0,32768,a)==ObjectReady::ready);CHECK(a!=b&&!std::memcmp(d.ram.data()+a,d.file.data(),32768));
    // Front buffers survive changing request epochs and pending DMA.
    uint32_t c=0;CHECK(cache.request(65536,32768,c)==ObjectReady::pending);cache.submitted();cache.begin_frame();
    CHECK(cache.request(32768,32768,b)==ObjectReady::ready);cache.submitted();cache.begin_frame();
    CHECK(cache.request(65536,32768,c)==ObjectReady::pending&&!cache.step());
    CHECK(!std::memcmp(d.ram.data()+a,d.file.data(),32768)&&!std::memcmp(d.ram.data()+b,d.file.data()+32768,32768));
    cache.submitted();cache.begin_frame(); // A is now two submitted generations old.
    CHECK(cache.request(65536,32768,c)==ObjectReady::pending);
    for(unsigned n=0;n<4;++n)CHECK(cache.step());CHECK(cache.request(65536,32768,c)==ObjectReady::ready);
    CHECK(!std::memcmp(d.ram.data()+c,d.file.data()+65536,32768));
    unsigned before=d.reads.size();CHECK(cache.request(65536,32768,c)==ObjectReady::ready);CHECK(!cache.step()&&d.reads.size()==before);
    CHECK(cache.request(3,512,c)==ObjectReady::failed&&cache.request(0,65536,c)==ObjectReady::failed);
    CHECK(cache.request(1024*1024,512,c)==ObjectReady::failed);
    // Colliding file offsets and two lengths at the same offset stay distinct.
    // Abandon the pending middle descriptor while its siblings remain live.
    Device aliases;ObjectDma indexed;
    CHECK(indexed.start(aliases.io(),aliases.file.size(),0,65536,32768));
    CHECK(indexed.hint(0,512)==ObjectReady::pending&&indexed.step());
    CHECK(indexed.request(66560,512,a)==ObjectReady::pending);
    CHECK(indexed.hint(133120,512,200)==ObjectReady::pending);
    CHECK(indexed.hint(0,1024)==ObjectReady::pending);
    indexed.abandon_frame();
    CHECK(!indexed.resident(66560,512,c)&&indexed.resident(0,512,a));
    CHECK(indexed.step()&&indexed.resident(133120,512,b));
    CHECK(indexed.step()&&indexed.resident(0,1024,c)&&c!=a);
    CHECK(indexed.request(66560,512,b)==ObjectReady::pending&&indexed.step());
    CHECK(!std::memcmp(aliases.ram.data()+b,aliases.file.data()+66560,512));
    // A 32 KiB texture cannot fit between alternating pinned 16 KiB banks.
    // A failed reservation must leave the reusable neighbours in RAM_G.
    {
    Device fragmented;ObjectDma mixed;
    CHECK(mixed.start(fragmented.io(),fragmented.file.size(),0,6*16384,32768));
    for(unsigned i=0;i<6;++i)CHECK(mixed.hint(i*16384,16384)==ObjectReady::pending&&mixed.step());
    for(unsigned i=1;i<6;i+=2)CHECK(mixed.request(i*16384,16384,a)==ObjectReady::ready);
    CHECK(mixed.request(8*16384,32768,b)==ObjectReady::pending&&!mixed.waiting_for_frame());
    const auto blocked=mixed.blocked_layout();
    CHECK(blocked.fragmented==1&&blocked.insufficient==0&&blocked.required==32768);
    CHECK(blocked.available==3*16384&&blocked.largest==16384&&blocked.current==3*16384&&!blocked.displayed_only);
    for(unsigned i=0;i<6;++i)CHECK(mixed.resident(i*16384,16384,a));
    mixed.begin_frame();
    for(unsigned i: {1u,3u})CHECK(mixed.request(i*16384,16384,a)==ObjectReady::ready);
    CHECK(mixed.request(8*16384,32768,b)==ObjectReady::pending&&mixed.step());
    CHECK(mixed.resident(8*16384,32768,b)&&b==4*16384);
    for(unsigned i=0;i<4;++i)CHECK(mixed.resident(i*16384,16384,a));
    // A queued, current-frame transfer cannot make its own allocation free.
    mixed.begin_frame();
    for(unsigned i=0;i<4;++i)CHECK(mixed.request(i*16384,16384,a)==ObjectReady::ready);
    CHECK(mixed.request(12*16384,32768,b)==ObjectReady::pending);
    CHECK(mixed.request(14*16384,32768,b)==ObjectReady::pending);
    CHECK(!mixed.waiting_for_frame()&&mixed.impossible_frames()>=1);
    mixed.abandon_frame();CHECK(!mixed.step());
    }
    Device bad;ObjectDma failed;CHECK(failed.start(bad.io(),bad.file.size(),0,8192));CHECK(failed.request(0,8192,c)==ObjectReady::pending);
    const unsigned before_failure=failed.progress();
    bad.fail=true;CHECK(failed.step()&&failed.progress()!=before_failure);
    CHECK(failed.request(0,8192,c)==ObjectReady::failed);
    Device hints;ObjectDma prefetch;CHECK(prefetch.start(hints.io(),hints.file.size(),32768,65536));
    CHECK(prefetch.hint(0,32768)==ObjectReady::pending);CHECK(prefetch.request(32768,32768,c)==ObjectReady::pending);
    CHECK(prefetch.step()&&hints.reads.back()==32768);while(prefetch.step()){};CHECK(prefetch.request(32768,32768,c)==ObjectReady::ready);
    CHECK(!prefetch.expand(32769)&&!prefetch.expand(65536)&&prefetch.expand(0));
    {
        Device device;ObjectDma pages;
        CHECK(pages.start(device.io(),device.file.size(),0,65536,32768));
        uint32_t full,first,second;
        CHECK(pages.request(32768,32768,full)==ObjectReady::pending);
        CHECK(pages.request(49152,16384,second)==ObjectReady::pending);
        while(pages.step()){}
        CHECK(pages.resident(32768,32768,full)&&pages.resident(49152,16384,second));
        CHECK(pages.request(32768,16384,first)==ObjectReady::ready&&first==full&&second==full+16384);
        CHECK(device.reads.size()==1&&!std::memcmp(device.ram.data()+second,device.file.data()+49152,16384));
    }
    Device retiring;ObjectDma front;CHECK(front.start(retiring.io(),retiring.file.size(),0,65536));
    CHECK(front.request(0,32768,a)==ObjectReady::pending);while(front.step()){};front.submitted();front.begin_frame();
    CHECK(front.request(32768,32768,b)==ObjectReady::pending);while(front.step()){};front.submitted();front.begin_frame();
    CHECK(front.request(65536,32768,c)==ObjectReady::pending&&!front.step());
    unsigned blocked=front.progress();
    CHECK(!front.retry_frame(blocked,false));
    front.retired();CHECK(front.retry_frame(blocked,true));
    CHECK(front.request(65536,32768,c)==ObjectReady::pending);while(front.step()){};
    CHECK(front.request(65536,32768,c)==ObjectReady::ready&&b!=c);
    CHECK(!std::memcmp(retiring.ram.data()+b,retiring.file.data()+32768,32768));
    // Retiring a swap preserves the visible bank. A confirmed raster stop
    // releases it while the new frame's demand for C still holds its bank.
    CHECK(front.request(98304,32768,a)==ObjectReady::pending&&!front.step());
    CHECK(!front.waiting_for_frame()&&front.blocked_by_display());
    unsigned park_progress=front.progress();
    front.display_parked();
    CHECK(front.retry_frame(park_progress,false));
    CHECK(front.request(98304,32768,a)==ObjectReady::pending&&a==b);
    while(front.step()){}
    CHECK(front.request(98304,32768,a)==ObjectReady::ready&&front.resident(65536,32768,c));
    CHECK(prefetch.request(65536,32768,c)==ObjectReady::pending);while(prefetch.step()){};CHECK(prefetch.request(65536,32768,c)==ObjectReady::ready);
    Device bulk;ObjectDma staged;auto io=bulk.io();io.warm=Device::warm;
    CHECK(staged.start(io,bulk.file.size(),0,65536,16384));
    CHECK(staged.hint(0,32768)==ObjectReady::pending&&staged.hint(0,32768)==ObjectReady::pending);
    CHECK(!staged.resident(0,32768,a));
    const unsigned before_warm=staged.progress();
    CHECK(!staged.step(false)&&bulk.warmed.empty()&&staged.progress()==before_warm);
    CHECK(staged.step()&&bulk.warmed.size()==1&&bulk.reads.empty()&&staged.progress()==before_warm);
    CHECK(staged.step(false)&&bulk.reads.size()==1&&bulk.max_slice==16384&&staged.progress()==before_warm);
    CHECK(staged.step()&&bulk.warmed.size()==2&&bulk.reads.size()==1&&staged.progress()==before_warm);
    CHECK(staged.step()&&staged.resident(0,32768,a)&&staged.resident(0,16384,b)&&a==b&&staged.progress()!=before_warm);
    CHECK(!std::memcmp(bulk.file.data(),bulk.ram.data()+a,32768));
    Device bank;ObjectDma combined;io=bank.io();io.warm=Device::warm;
    CHECK(combined.start(io,bank.file.size(),0,65536,32768));
    CHECK(combined.request(0,32768,a)==ObjectReady::pending);
    CHECK(combined.step()&&bank.warmed.size()==1&&bank.reads.empty());
    CHECK(!combined.step(false)); // give audio a turn between the two SD pages
    CHECK(combined.step()&&bank.warmed.size()==2&&bank.reads.empty());
    CHECK(combined.step(false)&&bank.reads.size()==1&&bank.max_slice==32768);
    CHECK(combined.resident(0,32768,a)&&!std::memcmp(bank.ram.data()+a,bank.file.data(),32768));
    Device ahead;ObjectDma queued;CHECK(queued.start(ahead.io(),ahead.file.size(),0,131072,32768));
    CHECK(queued.prefetch(0,32768)&&queued.prefetch(0,32768));
    CHECK(!queued.prefetch(32768,32768));
    CHECK(queued.request(65536,32768,c)==ObjectReady::pending);
    CHECK(queued.step()&&ahead.reads.back()==65536);
    while(queued.step()){};
    unsigned loaded,used;queued.prefetch_stats(loaded,used);CHECK(loaded==1&&!used);
    CHECK(queued.request(0,32768,a)==ObjectReady::ready);
    CHECK(queued.request(0,32768,a)==ObjectReady::ready);
    queued.prefetch_stats(loaded,used);CHECK(loaded==1&&used==1);
    CHECK(queued.prefetch(32768,32768)&&queued.step());
    CHECK(queued.prefetch(98304,32768)&&queued.step());
    CHECK(!queued.prefetch(131072,32768)&&queued.resident(0,32768,a));
    Device headroom;ObjectDma guarded;io=headroom.io();io.warm=Device::warm;
    CHECK(guarded.start(io,headroom.file.size(),0,65536,32768));
    CHECK(guarded.prefetch(32768,32768)&&guarded.step()&&guarded.step());
    uint32_t missing[1]{};
    CHECK(!guarded.pending_banks(missing,1));
    CHECK(!guarded.step(false,false)&&headroom.reads.empty());
    CHECK(guarded.request(32768,32768,a)==ObjectReady::pending);
    CHECK(guarded.pending_banks(missing,1)==1&&missing[0]==32768);
    CHECK(guarded.step(false,false)&&headroom.reads.size()==1);
    CHECK(!guarded.pending_banks(missing,1)&&guarded.resident(32768,32768,a));

    // Exact lookahead may reuse one cold displayed bank in a full cache.
    static constexpr unsigned bytes=32768;
    Device full;
    ObjectDma captured;
    CHECK(captured.start(full.io(),full.file.size(),0,3*bytes,bytes));
    CHECK(captured.request(0,bytes,a)==ObjectReady::pending&&captured.step());
    captured.submitted();
    captured.retired();
    captured.begin_frame();
    CHECK(captured.request(bytes,bytes,b)==ObjectReady::pending&&captured.step());
    CHECK(captured.prefetch(2*bytes,bytes,true)&&captured.step());
    captured.submitted();
    captured.retired();
    auto show_recent=[&](){
        captured.begin_frame();
        CHECK(captured.request(bytes,bytes,b)==ObjectReady::ready);
        captured.submitted();
        captured.retired();
    };
    for(unsigned generation=3;generation<=9;++generation)show_recent();
    CHECK(!captured.prefetch_captured(3*bytes,bytes)&&captured.resident(0,bytes,a));
    show_recent();
    CHECK(!captured.prefetch(3*bytes,bytes)&&!captured.prefetch(3*bytes,bytes,true));
    CHECK(!captured.prefetch_captured(3*bytes,bytes/2)&&captured.resident(0,bytes,a));
    CHECK(captured.prefetch(0,bytes,true)&&!captured.prefetch_captured(3*bytes,bytes));
    CHECK(captured.request(0,bytes,a)==ObjectReady::ready);
    CHECK(!captured.prefetch_captured(3*bytes,bytes)); // current demand still pins the cold bank
    captured.begin_frame();
    CHECK(captured.prefetch_captured(3*bytes,bytes));
    CHECK(!captured.prefetch_captured(4*bytes,bytes)&&!captured.resident(0,bytes,c));
    CHECK(captured.resident(bytes,bytes,c)&&captured.resident(2*bytes,bytes,c));
    unsigned reclaimed=0,reclaimed_used=0;
    captured.prefetch_stats(loaded,used,&reclaimed,&reclaimed_used);
    CHECK(reclaimed==1&&!reclaimed_used);
    CHECK(!captured.step(true,false)); // no speculative DMA while audio refills
    CHECK(captured.step()&&captured.resident(3*bytes,bytes,c)&&c==a);
    CHECK(!std::memcmp(full.ram.data()+c,full.file.data()+3*bytes,bytes));
    CHECK(captured.request(3*bytes,bytes,c)==ObjectReady::ready);
    CHECK(captured.request(3*bytes,bytes,c)==ObjectReady::ready);
    captured.prefetch_stats(loaded,used,&reclaimed,&reclaimed_used);
    CHECK(reclaimed==1&&reclaimed_used==1);

    Device transition;ObjectDma planned;
    CHECK(planned.start(transition.io(),transition.file.size(),0,65536,32768));
    CHECK(planned.prefetch(0,32768,true)&&planned.step());
    CHECK(planned.prefetch(32768,32768)&&planned.step());
    CHECK(planned.request(65536,32768,c)==ObjectReady::pending&&planned.step());
    CHECK(planned.resident(0,32768,a)&&!planned.resident(32768,32768,b));
    CHECK(planned.request(0,32768,a)==ObjectReady::ready);
    CHECK(planned.request(65536,32768,c)==ObjectReady::ready);
    planned.begin_frame();
    CHECK(planned.request(98304,32768,b)==ObjectReady::pending&&planned.step());
    CHECK(!planned.resident(0,32768,a)&&planned.resident(65536,32768,c));
    Device pressure;ObjectDma reclaimable;
    CHECK(reclaimable.start(pressure.io(),pressure.file.size(),0,32768,32768));
    CHECK(reclaimable.prefetch(0,32768,true)&&reclaimable.step());
    CHECK(reclaimable.request(32768,32768,b)==ObjectReady::pending&&reclaimable.step());
    CHECK(!reclaimable.resident(0,32768,a)&&reclaimable.resident(32768,32768,b));
    Device recurring;ObjectDma scene;
    CHECK(scene.start(recurring.io(),recurring.file.size(),0,65536,32768));
    CHECK(scene.prefetch_scene(0,32768)&&scene.step());
    CHECK(scene.request(0,32768,a)==ObjectReady::ready);
    CHECK(scene.request(32768,32768,b)==ObjectReady::pending&&scene.step());
    scene.begin_frame();
    CHECK(scene.request(65536,32768,c)==ObjectReady::pending&&scene.step());
    CHECK(scene.resident(0,32768,a)&&!scene.resident(32768,32768,b));
    CHECK(scene.request(98304,32768,b)==ObjectReady::pending&&scene.step());
    CHECK(!scene.resident(0,32768,a)&&scene.resident(65536,32768,c));
    Device cut;ObjectDma next_scene;
    CHECK(next_scene.start(cut.io(),cut.file.size(),0,3*bytes,bytes));
    CHECK(next_scene.hint(0,bytes)==ObjectReady::pending&&next_scene.step());
    CHECK(next_scene.request(bytes,bytes,b)==ObjectReady::pending&&next_scene.step());
    next_scene.submitted();next_scene.retired();next_scene.begin_frame();
    CHECK(next_scene.prefetch_transition(2*bytes,bytes)&&!next_scene.step(true,false));
    CHECK(next_scene.step()&&next_scene.prefetch_transition(3*bytes,bytes));
    CHECK(!next_scene.resident(0,bytes,a)&&next_scene.resident(bytes,bytes,b));
    next_scene.end_transition();
    CHECK(!next_scene.step()&&next_scene.resident(2*bytes,bytes,c));
    CHECK(next_scene.request(3*bytes,bytes,a)==ObjectReady::pending&&next_scene.step());
    CHECK(next_scene.request(2*bytes,bytes,c)==ObjectReady::ready);
    CHECK(!std::memcmp(cut.ram.data()+c,cut.file.data()+2*bytes,bytes));
    Device twice;ObjectDma lease;
    CHECK(lease.start(twice.io(),twice.file.size(),0,2*bytes,bytes));
    CHECK(lease.request(0,bytes,a)==ObjectReady::pending&&lease.step());
    CHECK(lease.prefetch_transition(0,bytes)); // visible in the outgoing animation
    CHECK(lease.request(0,bytes,a)==ObjectReady::ready);
    lease.submitted();lease.retired();lease.begin_frame();
    CHECK(lease.hint(bytes,bytes)==ObjectReady::pending&&lease.step());
    lease.submitted();lease.retired();lease.begin_frame();
    CHECK(lease.request(2*bytes,bytes,c)==ObjectReady::pending&&lease.step());
    CHECK(lease.resident(0,bytes,a)&&!lease.resident(bytes,bytes,b));
    lease.end_transition();
    CHECK(lease.request(3*bytes,bytes,b)==ObjectReady::pending&&!lease.resident(0,bytes,a));
    Device source_pages;ObjectDma mixed;
    {
        Device device;ObjectDma banks;
        CHECK(banks.start(device.io(),device.file.size(),0,3*bytes,bytes));
        for(unsigned i=0;i<3;++i)CHECK(banks.prefetch_scene(i*bytes,bytes)&&banks.step());
        banks.prioritize_transition_pair(3*bytes,4*bytes);
        CHECK(banks.prefetch_transition(3*bytes,bytes)&&banks.step());
        CHECK(banks.prefetch_transition(4*bytes,bytes)&&banks.step());
        CHECK(banks.request(5*bytes,bytes,a)==ObjectReady::pending&&banks.step());
        CHECK(banks.resident(3*bytes,bytes,b)&&banks.resident(4*bytes,bytes,c));
        // With every other slot pinned, demand still completes.
        CHECK(banks.request(6*bytes,bytes,a)==ObjectReady::pending&&banks.step());
        CHECK(banks.resident(6*bytes,bytes,b));
        banks.end_transition();
        CHECK(banks.request(7*bytes,bytes,c)==ObjectReady::pending&&banks.step());
        CHECK(!banks.resident(3*bytes,bytes,a)&&!banks.resident(4*bytes,bytes,a));
    }
    auto mixed_io=source_pages.io();
    mixed_io.warm=Device::warm;
    mixed_io.packed_warm_page=[](void*,uint32_t,unsigned){return 0x60000u;};
    mixed_io.copy_raw=[](void* p,uint32_t file,uint32_t ram,unsigned n){
        CHECK(file==bytes&&n==bytes);return Device::copy(p,file,ram,n);
    };
    CHECK(mixed.start(mixed_io,source_pages.file.size(),0,3*bytes,bytes));
    CHECK(mixed.request(0,bytes,a)==ObjectReady::pending);
    CHECK(mixed.prefetch_transition(bytes,bytes));
    CHECK(mixed.request(bytes,bytes,b)==ObjectReady::pending);
    while(mixed.step()){}
    // A packed stream is warmed first only with MS_PACKED_WARM (before k17b); now E6 reads its lines itself.
    CHECK(source_pages.warmed==(MS_PACKED_WARM?std::vector<uint32_t>({0x60000,bytes,bytes+16384}):
                                               std::vector<uint32_t>({bytes,bytes+16384})));
    CHECK(mixed.resident(bytes,bytes,b)&&!mixed.shared_warms());
    CHECK(!std::memcmp(source_pages.ram.data()+b,source_pages.file.data()+bytes,bytes));
    Device batch;ObjectDma deferred;
    CHECK(deferred.start(batch.io(),batch.file.size(),0,131072,32768));
    unsigned observed=deferred.progress();
    for(unsigned at=0;at<3*32768;at+=32768)CHECK(deferred.request(at,32768,a)==ObjectReady::pending);
    CHECK(!deferred.retry_frame(observed,false));
    CHECK(deferred.step()&&!deferred.retry_frame(observed,false));
    CHECK(deferred.step()&&!deferred.retry_frame(observed,true));
    CHECK(deferred.step()&&deferred.retry_frame(observed,false));
    CHECK(!deferred.retry_frame(observed,false));
    const auto loaded_before=batch.reads.size();
    for(unsigned at=0;at<3*32768;at+=32768)CHECK(deferred.request(at,32768,a)==ObjectReady::ready);
    CHECK(!deferred.step()&&batch.reads.size()==loaded_before);
    deferred.begin_frame();
    CHECK(deferred.request(98304,32768,a)==ObjectReady::pending);
    CHECK(deferred.request(131072,32768,b)==ObjectReady::pending);
    batch.fail=true;
    CHECK(deferred.step()&&deferred.retry_frame(observed,false));
    CHECK(deferred.request(98304,32768,a)==ObjectReady::failed);
    CHECK(deferred.pending_banks(missing,1)==1&&missing[0]==131072);
    Device packed;ObjectDma shared;
    auto packed_io=packed.io();
    packed_io.warm=Device::warm;
    packed_io.packed_warm_page=[](void*,uint32_t file,unsigned)->uint32_t{
        if(file<65536)return 0x60000;
        if(file==65536)return 0x64000;
        return 0;
    };
    CHECK(shared.start(packed_io,packed.file.size(),0,0x20000,32768));
    for(unsigned file=0;file<0x20000;file+=32768)CHECK(shared.request(file,32768,a)==ObjectReady::pending);
    // MS_PACKED_WARM: one acknowledged Evo page supplies both banks. A different packed page still needs one
    // warm, and the raw bank still needs two. Without it the packed banks go straight to E6 (it reads the
    // missing lines), even while audio forbids warms; only the raw bank warms its two pages.
    if(MS_PACKED_WARM){
        CHECK(!shared.step(false));
        while(shared.step()){}
        CHECK(shared.shared_warms()==1&&packed.warmed==std::vector<uint32_t>({0x60000,0x64000,98304,114688}));
    }else{
        for(unsigned n=0;n<3;++n)CHECK(shared.step(false));
        CHECK(!shared.step(false)&&shared.idle_reason()=='w');
        while(shared.step()){}
        CHECK(!shared.shared_warms()&&packed.warmed==std::vector<uint32_t>({98304,114688}));
    }
    CHECK(packed.reads.size()==4);
    for(unsigned file=0;file<0x20000;file+=32768)CHECK(shared.request(file,32768,a)==ObjectReady::ready);
    Device scroll;ObjectDma paced;
    auto paced_io=scroll.io();paced_io.warm=Device::warm;paced_io.copy_raw=Device::copy;
    CHECK(paced.start(paced_io,scroll.file.size(),0,0x40000,32768));
    CHECK(paced.prefetch_transition(0,32768));
    while(paced.step(true,true,true)){}
    CHECK(scroll.reads==std::vector<uint32_t>({0}));
    CHECK(paced.prefetch_transition(32768,32768));
    paced.begin_frame(true);
    CHECK(!paced.step(true,true,true));
    // A foreground request bypasses the presentation quota and the
    // speculative audio gate. Its two Evo pages must still be available.
    CHECK(paced.request(32768,32768,a)==ObjectReady::pending);
    CHECK(!paced.step(false,false,true));
    while(paced.step(true,false,true)){}
    CHECK(scroll.reads==std::vector<uint32_t>({0,32768}));
    CHECK(paced.prefetch_transition(65536,32768));
    CHECK(!paced.step(true,true,true));
    paced.submitted();
    while(paced.step(true,true,true)){}
    CHECK(scroll.reads==std::vector<uint32_t>({0,32768,65536}));
    CHECK(scroll.warmed.size()==6);
    {
        Device bus;ObjectDma ahead;
        constexpr unsigned bank=32768;
        CHECK(ahead.start(bus.io(),bus.file.size(),0,4*bank,bank));
        for(unsigned i=0;i<4;++i)CHECK(ahead.prefetch_captured(i*bank,bank));
        CHECK(!ahead.prefetch_captured(4*bank,bank)&&!ahead.step(true,false));
        CHECK(ahead.request(5*bank,bank,a)==ObjectReady::pending);
        CHECK(ahead.step(true,false)&&bus.reads==std::vector<uint32_t>({5*bank}));
        CHECK(ahead.resident(5*bank,bank,a)&&!std::memcmp(bus.ram.data()+a,bus.file.data()+5*bank,bank));
        CHECK(!ahead.step(true,false));
        while(ahead.step()){}
        CHECK(bus.reads.size()==4);
    }
    std::printf("Async Evo DMA -> RAM_G: demand priority, %u-byte slices, in-flight pins, two display generations, no lock during DMA, warm zero reads and failure propagation passed\n",d.max_slice);
}
