// SPDX-License-Identifier: MIT
#include "object_dma.h"
#include <cstring>
// 1: evict the least recently used span first and let predictions reclaim only banks not shown for ~2 s.
// 0: the earlier policy (fewest displaced pages first; predictions reclaim after 8 generations).
#ifndef MS_DMA_LRU
#define MS_DMA_LRU 1
#endif
// 0: a packed stream (bank, split bank, strip) goes straight to E6, which reads the missing 4 KiB lines of its
// Evo page from SD itself, so banks queued together share one exchange. 1: warm the whole 16 KiB page in an
// exchange of its own first (before k17b). Board k16a: an exchange ~9 ms + ~2 ms per bank, a warm ~13 ms, and
// only 1.45 banks per exchange because a bank waiting for its warm cannot join a batch.
#ifndef MS_PACKED_WARM
#define MS_PACKED_WARM 0
#endif
// Lookahead of a snapshot that will be shown (captured): banks it may replace (not shown for this many
// generations) and how many such loads may wait at once. 16/16 (C2AEA1C9) loaded more and was no faster
// at the mission 1 boss than 120/8 in the emulator, 2026-11-24.
#ifndef MS_CAPTURED_COLD
#define MS_CAPTURED_COLD 120
#endif
#ifndef MS_CAPTURED_QUEUE
#define MS_CAPTURED_QUEUE 8
#endif
namespace mslug {
namespace {struct Lock {const ObjectDmaIo& io;Lock(const ObjectDmaIo& i):io(i){io.lock(io.context);}~Lock(){io.unlock(io.context);}};}
bool ObjectDma::start(ObjectDmaIo io,uint32_t file_bytes,uint32_t first,uint32_t end,unsigned slice){
    if(started_||!io.lock||!io.unlock||!io.copy||!io.wake||!file_bytes||first>=end||end>0x300000||((first|end|slice)&511)||!slice||slice>65024)return false;
    io_=io;file_bytes_=file_bytes;first_=first/512;end_=end/512;slice_=slice;started_=true;
    std::memset(owners_,255,sizeof owners_);std::memset(lookup_,255,sizeof lookup_);return true;
}
bool ObjectDma::protected_entry(const Entry& e)const{
    return e.state==2||e.state==4||e.used==epoch_||
        (e.visible&&generation_-e.visible<2&&e.visible>retired_);
}
unsigned ObjectDma::reclaimable_span(unsigned need) const{
    // Compare complete destinations before evicting anything. A run between
    // two displayed banks can be too small even after every cold page is freed.
    unsigned best=end_,best_rank=~0u,best_pages=~0u,best_age=0;
    for(unsigned start=first_;start+need<=end_;){
        unsigned pos=start,next=start,rank=0,displaced=0,age=~0u;
        bool blocked=false;
        while(pos<start+need){
            const unsigned owner=owners_[pos];
            if(owner==none){
                do{++pos;}while(pos<end_&&owners_[pos]==none);
            }else{
                const auto& entry=entries_[owner];
                pos=entry.page+entry.pages;
                if(protected_entry(entry)){next=pos;blocked=true;break;}
                const unsigned priority=due_soon(entry.file)?4:unsigned(entry.retention);
                if(priority>rank)rank=priority;
                displaced+=entry.pages;
                const unsigned since=order_-entry.order;
                if(since<age)age=since;
            }
            if(next==start)next=pos;
        }
        // Least recently used first: banks and strips differ in size, and preferring the span that
        // displaces fewest pages evicted strips and banks drawn a frame ago, which came straight back.
        if(!blocked){
            const bool better=MS_DMA_LRU?(age>best_age||(age==best_age&&displaced<best_pages)):
                                         (displaced<best_pages||(displaced==best_pages&&age>best_age));
            if(rank<best_rank||(rank==best_rank&&better)){
                best=start;best_rank=rank;best_pages=displaced;best_age=age;
            }
        }
        start=next;
    }
    return best;
}
bool ObjectDma::fits_after_io(unsigned need){
    unsigned start=first_,largest=0,current=0,displayed_only=0;
    for(unsigned p=first_;p<end_;){
        const unsigned owner=owners_[p];
        if(owner==none){++p;}
        else{
            const auto& e=entries_[owner];p=e.page+e.pages;
            // These pins survive completion of every queued transfer.
            if(e.used==epoch_){current+=e.pages;start=p;}
            else if(e.visible&&generation_-e.visible<2&&e.visible>retired_){displayed_only+=e.pages;start=p;}
        }
        if(p-start>=need)return true;
        if(p-start>largest)largest=p-start;
    }
    blocked_layout_.required=need*512;
    blocked_layout_.current=current*512;
    blocked_layout_.displayed_only=displayed_only*512;
    blocked_layout_.available=(end_-first_-current-displayed_only)*512;
    blocked_layout_.largest=largest*512;
    return false;
}
ObjectDma::BlockedLayout ObjectDma::blocked_layout()const{
    Lock lock(io_);return blocked_layout_;
}
unsigned ObjectDma::find_slot(uint32_t file,unsigned bytes) const{
    for(unsigned slot=lookup_[bucket(file)];slot!=none;slot=entries_[slot].next){
        const auto& entry=entries_[slot];
        if(entry.file==file&&entry.pages*512u==bytes)return slot;
    }
    return none;
}
unsigned ObjectDma::covering_slot(uint32_t file,unsigned bytes)const{
    const unsigned exact=find_slot(file,bytes);
    if(exact!=none||bytes!=16384||(file&16383))return exact;
    // A prior full-bank DMA already owns both Evo pages, even while pending.
    return find_slot(file&~32767u,32768);
}
void ObjectDma::diag(unsigned out[7]){
    Lock lock(io_);
    out[0]=diag_pages_sum_;out[1]=diag_pages_max_;out[2]=diag_frames_;
    for(unsigned i=0;i<4;++i){out[3+i]=diag_age_[i];diag_age_[i]=0;}
    diag_pages_sum_=diag_pages_max_=diag_frames_=0;
}
void ObjectDma::erase(unsigned slot){
    auto& e=entries_[slot];
    if(e.state==3)evicted_at_[(e.file>>14)&2047]=generation_+1;
    auto* link=&lookup_[bucket(e.file)];
    while(*link!=slot)link=&entries_[*link].next;
    *link=e.next;
    for(unsigned p=e.page;p<e.page+e.pages;++p)owners_[p]=none;
    e=Entry{};
}
void ObjectDma::begin_frame(bool retry){
    if(!started_)return;
    Lock lock(io_);
    if(!retry){++epoch_;epoch_reset();}
    allocation_blocked_=blocked_until_swap_=false;
}
unsigned ObjectDma::progress() const{
    Lock lock(io_);
    return progress_;
}
bool ObjectDma::retry_frame(unsigned& observed_progress,bool swap_retired) const{
    Lock lock(io_);
    if(observed_progress==progress_&&!swap_retired)return false;
    observed_progress=progress_;
    if(allocation_blocked_)return true;
    bool pending=false,failed=false;
    for_epoch([&](unsigned i){
        const auto& entry=entries_[i];
        if(entry.state==4){failed=true;return true;}
        if(entry.state==1||entry.state==2)pending=true;
        return false;
    });
    return failed||!pending;
}
bool ObjectDma::waiting_for_frame(){
    Lock lock(io_);
    if(blocked_until_swap_){
        ++impossible_frames_;
        if(blocked_layout_.available>=blocked_layout_.required)++blocked_layout_.fragmented;
        else ++blocked_layout_.insufficient;
        return false;
    }
    if(!allocation_blocked_||busy_)return true;
    bool queued=false;
    for_epoch([&](unsigned i){return queued=entries_[i].state==1;});
    return queued;
}
unsigned ObjectDma::pending_banks(uint32_t* files,unsigned capacity) const{
    Lock lock(io_);
    unsigned count=0;
    for(unsigned i=0;i<active_end_;++i){
        const auto& entry=entries_[i];
        if(entry.used!=epoch_||(entry.state!=1&&entry.state!=2))continue;
        if(count<capacity)files[count]=entry.file;
        ++count;
    }
    return count;
}
void ObjectDma::queue_counts(unsigned out[3]) const{
    Lock lock(io_);
    out[0]=out[1]=out[2]=0;
    for(unsigned i=0;i<active_end_;++i){
        const auto& e=entries_[i];
        if(e.state==2)++out[2];
        else if(e.state==1)++out[e.used==epoch_?0:1];
    }
}
unsigned ObjectDma::frame_state() const{
    Lock lock(io_);
    unsigned state=0;
    for_epoch([&](unsigned i){
        const auto& e=entries_[i];
        if(!e.state||e.state==3)return false;
        if(e.state==4){state=2;return true;}
        state=1;return false;
    });
    return state;
}
void ObjectDma::abandon_frame(){
    Lock lock(io_);
    blocked_until_swap_=false;
    for_epoch([&](unsigned slot){if(entries_[slot].state==1)erase(slot);return false;});
    ++epoch_;epoch_reset();
}
void ObjectDma::submitted(){
    if(!started_)return;
    Lock lock(io_);++generation_;blocked_until_swap_=false;
    unsigned pages=0;
    for_epoch([&](unsigned i){
        auto& e=entries_[i];
        if(e.state==3&&e.visible!=generation_){e.visible=generation_;pages+=e.pages;}
        return false;
    });
    diag_pages_sum_+=pages;if(pages>diag_pages_max_)diag_pages_max_=pages;++diag_frames_;
    // 256 x reloads per shown frame, averaged over ~8 frames.
    reload_ema_=reload_ema_-reload_ema_/8+recent_reloads_*32;recent_reloads_=0;
    if(reload_ema_>=256)thrashing_=true;else if(reload_ema_<64)thrashing_=false;
}
bool ObjectDma::thrashing() const{if(!started_)return false;Lock lock(io_);return thrashing_;}
void ObjectDma::retired(){if(!started_)return;Lock lock(io_);if(generation_)retired_=generation_-1;blocked_until_swap_=false;}
bool ObjectDma::blocked_by_display() const {
    Lock lock(io_);
    return blocked_until_swap_ && blocked_layout_.displayed_only &&
        blocked_layout_.available+blocked_layout_.displayed_only>=blocked_layout_.required;
}
void ObjectDma::display_parked(){
    Lock lock(io_);
    retired_=generation_;
    blocked_until_swap_=false;
    ++progress_;
}
bool ObjectDma::expand(uint32_t first){if(!started_||(first&511))return false;Lock lock(io_);if(first/512>first_)return false;first_=first/512;blocked_until_swap_=false;return true;}
ObjectReady ObjectDma::acquire(uint32_t file,unsigned bytes,uint32_t& ramg,unsigned priority,bool frame,Prefetch mode,bool raw){
    if(!started_||(file&511)||!bytes||(bytes&511)||bytes>65024||file>file_bytes_||bytes>file_bytes_-file||priority>255)return ObjectReady::failed;
    const bool speculative=mode!=Prefetch::none;
    const auto retention=mode==Prefetch::scene?Retention::scene:
        mode==Prefetch::transition?Retention::transition:
        mode==Prefetch::retain?Retention::until_used:Retention::normal;
    {Lock lock(io_);
        if(bytes>(end_-first_)*512)return ObjectReady::failed;
        auto resolved=[&](Entry& e){
            if(frame){
                if(e.used!=epoch_)epoch_add(unsigned(&e-entries_));
                e.used=epoch_;
                // Return-scene banks can also occur in the preceding animation.
                // Keep the transition lease through that first use.
                if(e.retention==Retention::until_used)e.retention=Retention::normal;
            }else if(e.state!=4&&retention>e.retention&&
                     (retention>=Retention::transition||e.used!=epoch_)){
                e.retention=retention;
            }
            if(priority>e.priority)e.priority=uint8_t(priority);
            if(e.state==3){
                e.order=++order_;
                if(frame&&e.speculative){
                    e.speculative=false;
                    ++prefetch_hits_;
                    if(e.captured_reclaim)++captured_reclaim_hits_;
                }
            }
            ramg=e.page*512+(file-e.file);
            return e.state==3?ObjectReady::ready:e.state==4?ObjectReady::failed:ObjectReady::pending;
        };
        const unsigned existing=covering_slot(file,bytes);
        if(existing!=none)return resolved(entries_[existing]);
        if(frame&&blocked_until_swap_)return ObjectReady::pending;
        if(speculative){
            unsigned queued=0;
            for(unsigned i=0;i<active_end_;++i){
                const auto& e=entries_[i];
                if(e.speculative&&(e.state==1||e.state==2))++queued;
            }
            // A captured successor supplies actual visible banks. Reserve a
            // small batch while audio owns the file channel. Demand can evict
            // all queued entries except the one already in flight.
            if(queued>=(mode==Prefetch::captured?unsigned(MS_CAPTURED_QUEUE):1u))return ObjectReady::capacity;
        }
        unsigned need=bytes/512,slot=slots,page=end_;
        bool captured_reclaim=false;
        for(;;){
            for(slot=0;slot<active_end_&&entries_[slot].state;++slot){}
            // owners_ covers every 512-byte sector. Skip allocated runs
            // by their descriptor rather than rereading each sector in PSRAM.
            unsigned run=0;page=end_;
            for(unsigned p=first_;p<end_;){
                const unsigned owner=owners_[p];
                if(owner!=none){
                    p=entries_[owner].page+entries_[owner].pages;
                    run=0;
                }else{
                    ++p;
                    if(++run==need){page=p-need;break;}
                }
            }
            if(slot<slots&&page<end_)break;
            if(speculative){
                // A captured successor may replace one cold bank of exactly
                // the same size after its last displayed generation retired.
                // Predictions and retained plans use only spare RAM_G.
                if(mode!=Prefetch::captured&&mode!=Prefetch::transition)return ObjectReady::capacity;
                // Not shown for ~2 s: enemy and effect animations cycle slower than the 8 generations
                // used before, and a bank reclaimed by a prediction was then loaded again on demand.
                constexpr unsigned cold_generations=MS_DMA_LRU?MS_CAPTURED_COLD:8;
                const bool near=mode==Prefetch::transition&&due_soon(file);
                unsigned cold=slots;
                for(unsigned n=0;n<active_end_;++n){
                    const auto& e=entries_[n];
                    if(e.state!=3||e.pages!=need||protected_entry(e)||due_soon(e.file))continue;
                    if(e.retention!=Retention::normal&&!(near&&e.retention==Retention::scene))continue;
                    if(e.visible&&(e.visible>retired_||retired_-e.visible<cold_generations))continue;
                    if(mode==Prefetch::captured&&(e.speculative||!e.visible))continue;
                    if(cold==slots||e.retention<entries_[cold].retention||
                       (e.retention==entries_[cold].retention&&int32_t(e.order-entries_[cold].order)<0))cold=n;
                }
                if(cold==slots)return ObjectReady::capacity;
                slot=cold;
                page=entries_[cold].page;
                erase(cold);
                captured_reclaim=true;
                ++captured_reclaims_;
                break;
            }
            if(page==end_){
                page=reclaimable_span(need);
                if(page==end_){
                    if(frame){allocation_blocked_=true;blocked_until_swap_=!fits_after_io(need);}
                    return ObjectReady::pending;
                }
                for(unsigned p=page;p<page+need;){
                    const unsigned owner=owners_[p];
                    if(owner==none){++p;continue;}
                    p=entries_[owner].page+entries_[owner].pages;
                    erase(owner);slot=owner;
                }
                break;
            }
            // A contiguous run already exists but all descriptors are in use.
            unsigned victim=slots;
            for(unsigned n=0;n<active_end_;++n){const auto& e=entries_[n];
                if(!e.state||protected_entry(e))continue;
                if(victim==slots){victim=n;continue;}
                const auto& best=entries_[victim];
                // Live demand can reclaim either bank as a last resort.
                if(due_soon(e.file)!=due_soon(best.file)){if(!due_soon(e.file))victim=n;continue;}
                // Reclaim ordinary entries first, then one-use plans, then recurring banks.
                if(e.retention!=best.retention){if(e.retention<best.retention)victim=n;continue;}
                if(int32_t(e.order-best.order)<0)victim=n;
            }
            if(victim==slots){
                if(frame)allocation_blocked_=true;
                return ObjectReady::pending;
            }
            erase(victim);
        }
        if(slot==active_end_)++active_end_;
        if(frame){
            const uint32_t gone=evicted_at_[(file>>14)&2047];
            const uint32_t age=generation_+1-gone;
            ++diag_age_[!gone?3:age<60?0:age<300?1:2];
            if(gone&&age<60)++recent_reloads_;
        }
        if(frame)epoch_add(slot);
        auto& e=entries_[slot];e.file=file;e.used=frame?epoch_:0;e.order=++order_;e.page=uint16_t(page);e.pages=uint16_t(need);e.priority=uint8_t(priority);e.state=1;
        e.raw=raw&&io_.copy_raw;e.speculative=speculative;e.retention=retention;e.captured_reclaim=captured_reclaim;
        auto& head=lookup_[bucket(file)];
        e.next=head;
        head=uint16_t(slot);
        for(unsigned p=page;p<page+need;++p)owners_[p]=uint16_t(slot);
        ramg=page*512;
    }
    io_.wake(io_.context);return ObjectReady::pending;
}
ObjectReady ObjectDma::request(uint32_t file,unsigned bytes,uint32_t& ramg,unsigned priority){return acquire(file,bytes,ramg,priority,true);}
ObjectReady ObjectDma::hint(uint32_t file,unsigned bytes,unsigned priority,bool raw){uint32_t unused=0;return acquire(file,bytes,unused,priority,false,Prefetch::none,raw);}
bool ObjectDma::prefetch(uint32_t file,unsigned bytes,bool retain_until_used,bool raw){
    uint32_t unused=0;
    const auto status=acquire(file,bytes,unused,16,false,retain_until_used?Prefetch::retain:Prefetch::spare,raw);
    return status==ObjectReady::pending||status==ObjectReady::ready;
}
bool ObjectDma::prefetch_scene(uint32_t file,unsigned bytes){
    uint32_t unused=0;
    const auto status=acquire(file,bytes,unused,16,false,Prefetch::scene);
    return status==ObjectReady::pending||status==ObjectReady::ready;
}
bool ObjectDma::prefetch_captured(uint32_t file,unsigned bytes){
    uint32_t unused=0;
    const auto status=acquire(file,bytes,unused,16,false,Prefetch::captured);
    return status==ObjectReady::pending||status==ObjectReady::ready;
}
bool ObjectDma::prefetch_transition(uint32_t file,unsigned bytes){
    uint32_t unused=0;
    const auto status=acquire(file,bytes,unused,16,false,Prefetch::transition,true);
    return status==ObjectReady::pending||status==ObjectReady::ready;
}
void ObjectDma::prioritize_transition_pair(uint32_t first,uint32_t second){
    Lock lock(io_);
    next_files_[0]=first;next_files_[1]=second;
}
void ObjectDma::end_transition(){
    Lock lock(io_);
    next_files_[0]=next_files_[1]=UINT32_MAX;
    for(unsigned i=0;i<active_end_;++i){
        auto& e=entries_[i];
        if(e.retention!=Retention::transition)continue;
        if(e.speculative&&e.state==1&&!protected_entry(e))erase(i);
        else e.retention=Retention::normal;
    }
}
void ObjectDma::prefetch_stats(unsigned& loaded,unsigned& used,unsigned* reclaimed,unsigned* reclaimed_used) const{
    Lock lock(io_);loaded=prefetched_;used=prefetch_hits_;
    if(reclaimed)*reclaimed=captured_reclaims_;
    if(reclaimed_used)*reclaimed_used=captured_reclaim_hits_;
}
bool ObjectDma::resident(uint32_t file,unsigned bytes,uint32_t& ramg){
    if(!started_)return false;
    Lock lock(io_);
    const unsigned slot=covering_slot(file,bytes);
    if(slot==none||entries_[slot].state!=3)return false;
    ramg=entries_[slot].page*512+(file-entries_[slot].file);
    return true;
}
unsigned ObjectDma::copy_bytes(const Entry& entry)const{
    // A whole packed stream (bank, split bank or background strip) goes in one E6, whatever its size.
    if(!entry.raw&&!entry.done&&io_.packed_warm_page&&io_.packed_warm_page(io_.context,entry.file,entry.pages*512u))
        return entry.pages*512u;
    const unsigned remaining=entry.pages*512-entry.done;
    unsigned bytes=remaining<slice_?remaining:slice_;
    if(!io_.warm)return bytes;
    constexpr unsigned page_bytes=16384;
    const unsigned within=(entry.file+entry.done)&(page_bytes-1);
    if(!within&&bytes>=page_bytes)return bytes&~(page_bytes-1);
    const unsigned short_slice=page_bytes-within<8192?page_bytes-within:8192;
    return bytes<short_slice?bytes:short_slice;
}
bool ObjectDma::needs_warm(const Entry& entry)const{
    const unsigned bytes=copy_bytes(entry);
    if(!io_.warm||entry.warmed>=entry.done+bytes)return false;
    if(!entry.raw&&!entry.done&&bytes==entry.pages*512u&&io_.packed_warm_page){
        const uint32_t page=io_.packed_warm_page(io_.context,entry.file,bytes);
        if(page)return MS_PACKED_WARM&&!recently_read(page);
    }
    return bytes>=16384;
}
bool ObjectDma::batchable(const Entry& e,unsigned bytes)const{
    return io_.copy_batch&&io_.packed_warm_page&&!e.raw&&!e.done&&bytes==e.pages*512u&&
        io_.packed_warm_page(io_.context,e.file,bytes)&&!needs_warm(e);
}
bool ObjectDma::step(bool allow_warm,bool allow_speculation,bool pace_transition){
    if(!started_)return false;
    unsigned slot=slots,n=0,warmed=0;uint32_t file=0,ramg=0;bool warm=false,packed_page=false,raw=false;
    unsigned batch[batch_limit],count=0,batch_bytes[batch_limit];uint32_t batch_files[batch_limit],batch_ramgs[batch_limit];
    bool traced_current=false;
    {Lock lock(io_);if(busy_){idle_reason_='b';return false;}
        bool warm_gated=false,speculation_gated=false;
        for(unsigned i=0;i<active_end_;++i){
            const auto& entry=entries_[i];
            const bool current=entry.used==epoch_;
            if(entry.state!=1)continue;
            if(!allow_warm&&needs_warm(entry)){warm_gated=true;continue;}
            if(entry.speculative&&!current){
                if(!allow_speculation){speculation_gated=true;continue;}
                if(pace_transition&&entry.raw&&entry.retention==Retention::transition&&
                   last_background_generation_==generation_)continue;
            }
            if(slot==slots){slot=i;continue;}
            const auto& selected=entries_[slot];
            const bool selected_current=selected.used==epoch_;
            if(current!=selected_current){if(current)slot=i;continue;}
            if(entry.priority>selected.priority||
               (entry.priority==selected.priority&&int32_t(entry.order-selected.order)<0))slot=i;
        }
        if(slot==slots){
            idle_reason_=warm_gated?'w':speculation_gated?'s':allocation_blocked_?'R':'n';
            return false;
        }
        idle_reason_=0;
        auto& e=entries_[slot];e.state=2;busy_=true;n=copy_bytes(e);traced_current=e.used==epoch_;
        file=e.file+e.done;ramg=e.page*512+e.done;
        raw=e.raw;
        warm=needs_warm(e);
        // Leave a new presentation between discretionary direct copies.
        // A bank needed by the current snapshot bypasses this limit.
        if(pace_transition&&!warm&&raw&&e.retention==Retention::transition&&e.speculative&&e.used!=epoch_)
            last_background_generation_=generation_;
        // The SD fill is interruptible between Evo pages. A fully prepared
        // aligned bank goes to RAM_G in one E6 transaction.
        if(warm){
            const uint32_t packed=!raw&&!e.done&&n==e.pages*512u&&io_.packed_warm_page?
                io_.packed_warm_page(io_.context,file,n):0;
            if(packed){
                packed_page=true;
                file=packed;
                warmed=e.done+n;
            }else{
                if(e.warmed>e.done)file=e.file+e.warmed;
                warmed=file-e.file+16384;
            }
        }
        // An exchange costs ~7 ms on the board whatever it carries: banks of the same class (this
        // frame's, or ahead) that are ready to send go with this one, best first.
        if(!warm&&batchable(e,n)){
            const bool current=e.used==epoch_;
            batch[0]=slot;batch_files[0]=file;batch_ramgs[0]=ramg;batch_bytes[0]=n;count=1;
            const unsigned limit=current?batch_limit:ahead_batch_limit;
            while(count<limit){
                unsigned best=slots;
                for(unsigned i=0;i<active_end_;++i){
                    const auto& entry=entries_[i];
                    if(entry.state!=1||(entry.used==epoch_)!=current)continue;
                    if(entry.speculative&&!current&&!allow_speculation)continue;
                    if(!batchable(entry,copy_bytes(entry)))continue;
                    if(best==slots||entry.priority>entries_[best].priority||
                       (entry.priority==entries_[best].priority&&int32_t(entry.order-entries_[best].order)<0))best=i;
                }
                if(best==slots)break;
                auto& b=entries_[best];b.state=2;
                batch[count]=best;batch_files[count]=b.file;batch_ramgs[count]=b.page*512u;batch_bytes[count]=copy_bytes(b);++count;
            }
            if(count==1)count=0;
        }
    }
    const uint32_t traced_from=io_.trace?io_.millis(io_.context):0;
    if(count){
        unsigned done=0;
        const bool okay=io_.copy_batch(io_.context,batch_files,batch_ramgs,batch_bytes,count,done);
        if(io_.trace)io_.trace(io_.context,'G',count,traced_current,traced_from,io_.millis(io_.context)-traced_from);
        Lock lock(io_);busy_=false;
        for(unsigned k=0;k<count;++k){
            auto& e=entries_[batch[k]];const unsigned bytes=batch_bytes[k];
            if(okay||k<done){
                mark_read(io_.packed_warm_page(io_.context,e.file,bytes));
                e.done=uint16_t(e.done+bytes);e.state=e.done==e.pages*512?3:1;++transfers_;transferred_+=bytes;
                if(e.state==3&&e.speculative)++prefetched_;
            }
            else e.state=k==done?4:1;
            if(e.state!=1||(allocation_blocked_&&e.used!=epoch_))++progress_;
        }
        return true;
    }
    // No cache lock is held while FileChannel waits for the Evo reply.
    const auto copy=raw?io_.copy_raw:io_.copy;
    bool okay=warm?io_.warm(io_.context,file):copy(io_.context,file,ramg,n);
    if(io_.trace)io_.trace(io_.context,warm?'W':'g',1,traced_current,traced_from,io_.millis(io_.context)-traced_from);
    {Lock lock(io_);auto& e=entries_[slot];busy_=false;
        if(okay&&warm){
            e.warmed=uint16_t(warmed);e.state=1;
            if(packed_page)mark_read(file);
            // A successful full Evo page read also supplies other pending
            // banks of this frame stored on that exact page. E6 still checks
            // its Evo cache tag and fills on a miss before the SPI transfer.
            if(packed_page)for(unsigned i=0;i<active_end_;++i){
                auto& other=entries_[i];
                const unsigned other_bytes=other.state==1?copy_bytes(other):0;
                if(other.state!=1||other.used!=epoch_||other.done||other.warmed||other.raw||other_bytes!=other.pages*512u)continue;
                if(io_.packed_warm_page(io_.context,other.file,other_bytes)!=file)continue;
                other.warmed=32768;
                ++shared_warms_;
            }
        }
        else if(okay){
            if(!raw&&!e.done&&n==e.pages*512u&&io_.packed_warm_page)mark_read(io_.packed_warm_page(io_.context,e.file,n));
            e.done=uint16_t(e.done+n);e.state=e.done==e.pages*512?3:1;++transfers_;transferred_+=n;
            if(e.state==3&&e.speculative)++prefetched_;
        }
        else e.state=4;
        // The render retry only needs to wake when it can resolve a source
        // or retry an allocation blocked by an in-flight speculative bank.
        if(e.state!=1||(allocation_blocked_&&e.used!=epoch_))++progress_;
    }
    return true;
}
}
