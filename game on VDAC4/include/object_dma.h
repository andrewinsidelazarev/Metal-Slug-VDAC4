// SPDX-License-Identifier: MIT
#pragma once
#include "object_video.h"
namespace mslug {
struct ObjectDmaIo {
    void* context;
    void (*lock)(void*);
    void (*unlock)(void*);
    // Worker-only Evo DMA. No graphics bytes enter the ESP heap.
    bool (*copy)(void*,uint32_t file,uint32_t ramg,unsigned bytes);
    void (*wake)(void*);
    bool (*warm)(void*,uint32_t file)=nullptr; // 16 KiB from SD into an Evo page
    // Return the Evo page for a packed 32 KiB bank or 8 KiB split bank, or zero for a raw bank.
    // bytes: the RAM_G bank size requested; a page is returned only for a packed stream of that size.
    uint32_t (*packed_warm_page)(void*,uint32_t file,unsigned bytes)=nullptr;
    bool (*copy_raw)(void*,uint32_t file,uint32_t ramg,unsigned bytes)=nullptr;
    // Up to ObjectDma::batch_limit packed banks in one Evo exchange, in order. done: banks loaded
    // (all of them when it returns true); after a failure the rest are queued again.
    bool (*copy_batch)(void*,const uint32_t* files,const uint32_t* ramgs,const unsigned* bytes,unsigned n,unsigned& done)=nullptr;
    // Link trace (emulator builds with MS_LINK_TRACE): one call per loader exchange. kind: G batch, g one
    // E6, W SD warm; n banks; current: for the frame being prepared (else ahead/speculative).
    uint32_t (*millis)(void*)=nullptr;
    void (*trace)(void*,char kind,unsigned n,bool current,uint32_t began_ms,uint32_t ms)=nullptr;
    // Record builds: a bank (key = entry file) is now whole in RAM_G; current — the frame being prepared asked for it.
    void (*loaded)(void*,uint32_t file,bool current)=nullptr;
};
class ObjectDma {
public:
    bool start(ObjectDmaIo,uint32_t file_bytes,uint32_t ramg_first,uint32_t ramg_end,unsigned slice=8192);
    // Keep the same resource pins while retrying an immutable snapshot.
    void begin_frame(bool retry=false);
    bool waiting_for_frame();
    // Banks of the current frame: 0 — all in RAM_G, 1 — still loading, 2 — a transfer failed.
    unsigned frame_state() const;
    unsigned pending_banks(uint32_t* files,unsigned capacity) const;
    // Queue snapshot for stall logs: [0] queued for this frame, [1] queued ahead, [2] in flight.
    void queue_counts(unsigned out[3]) const;
    unsigned progress() const;
    // Recheck a pending snapshot once its transfers finish or space may free up.
    bool retry_frame(unsigned& observed_progress,bool swap_retired) const;
    void abandon_frame();
    ObjectReady request(uint32_t file,unsigned bytes,uint32_t& ramg,unsigned priority=128);
    // Банки, которые кадр взял из своего кэша вместо request(): одной блокировкой отмечает каждый так же, как
    // request() отметил бы загруженный. false — какого-то нет в RAM_G по прежнему адресу (или он не загружен).
    bool touch(const BankUse* banks,unsigned count);
    // Bank keys (file offsets) the frame being prepared uses — this epoch's entries; record builds.
    unsigned epoch_files(uint32_t* files,unsigned capacity) const;
    ObjectReady hint(uint32_t file,unsigned bytes,unsigned priority=1,bool raw=false);
    bool prefetch(uint32_t file,unsigned bytes,bool retain_until_used=false,bool raw=false);
    // Scene-plan banks recur. Prefer to keep them after use, but allow demand eviction.
    bool prefetch_scene(uint32_t file,unsigned bytes);
    bool prefetch_captured(uint32_t file,unsigned bytes);
    bool prefetch_transition(uint32_t file,unsigned bytes);
    void prioritize_transition_pair(uint32_t first,uint32_t second);
    void end_transition();
    void prefetch_stats(unsigned& loaded,unsigned& used,unsigned* reclaimed=nullptr,unsigned* reclaimed_used=nullptr) const;
    bool resident(uint32_t file,unsigned bytes,uint32_t& ramg);
    // Pins both displayed generations. Pending DMA is pinned independently.
    void submitted();
    // Caller has observed that the preceding swap retired the older DL.
    void retired();
    // Only after SLOT1 has stopped rerendering the published framebuffer.
    void display_parked();
    bool blocked_by_display() const;
    // Reclaim the loader's RAM_G only after its display list has retired.
    bool expand(uint32_t ramg_first);
    bool step(bool allow_warm=true,bool allow_speculation=true,bool pace_transition=false); // one SD page or DMA slice, then recheck audio
    // USB loader (MSLUG.DAT on the ESP's USB drive), next to step() on the Evo pipe. usb_take picks the best
    // queued bank that is not in flight — the same choice as step(), no warms — as one whole stream (bytes = the
    // RAM_G size of a packed bank or strip, raw false) or a raw slice; up to usb_limit at once (one being read
    // from the drive while another is inflated and written). usb_done finishes it; a failed one goes back to the
    // queue for step().
    struct UsbJob {unsigned slot=0;uint32_t file=0,ramg=0;unsigned bytes=0;bool raw=false,current=false;uint32_t began=0;};
    static constexpr unsigned usb_limit=2;
    bool usb_take(bool allow_speculation,bool pace_transition,UsbJob& job);
    void usb_done(const UsbJob& job,bool okay);
    // Why the last step() found nothing to do: b busy, w only warms (audio short), s only speculation
    // (audio short), R the frame's allocation is blocked (RAM_G), n nothing queued.
    char idle_reason()const{return idle_reason_;}
    unsigned transfers()const{if(!started_)return 0;io_.lock(io_.context);unsigned n=transfers_;io_.unlock(io_.context);return n;}
    unsigned transferred_bytes()const{if(!started_)return 0;io_.lock(io_.context);unsigned n=transferred_;io_.unlock(io_.context);return n;}
    unsigned shared_warms()const{io_.lock(io_.context);unsigned n=shared_warms_;io_.unlock(io_.context);return n;}
    unsigned impossible_frames()const{io_.lock(io_.context);unsigned n=impossible_frames_;io_.unlock(io_.context);return n;}
    struct BlockedLayout {
        unsigned fragmented=0, insufficient=0, required=0, available=0, largest=0;
        unsigned current=0, displayed_only=0;
    };
    BlockedLayout blocked_layout()const;
private:
    static constexpr unsigned slots=512,pages=6144,none=65535;
public:
    static constexpr unsigned batch_limit=5;
    // Banks loaded ahead share an exchange only up to this many: five background strips with their SD line
    // fills held the link ~116 ms (emulator k17e) while a frame waited for one bank behind them.
    static constexpr unsigned ahead_batch_limit=3;
private:
    enum class Prefetch {none,spare,retain,scene,captured,transition};
    enum class Retention : uint8_t {normal,until_used,transition,scene};
    struct Entry {uint32_t file=0,used=0,visible=0,order=0;uint16_t page=0,pages=0,done=0,warmed=0;uint8_t state=0,priority=0;bool speculative=false,captured_reclaim=false,raw=false;Retention retention=Retention::normal;uint16_t next=none;} entries_[slots];
    static_assert(sizeof(Entry)==32,"DMA descriptors must fit their original memory budget");
    uint16_t owners_[pages]{};
    // Heads of chains of live descriptors. 512 buckets for up to 512 descriptors: with 128 a boss frame walked
    // chains of ~4 entries per request, each a D-cache miss in PSRAM (~4K cycles per request in the emulator).
    static constexpr unsigned buckets=512;
    uint16_t lookup_[buckets]{};
    static unsigned bucket(uint32_t file){return ((file>>9)^(file>>15)^(file>>22))&(buckets-1);}
    unsigned find_slot(uint32_t file,unsigned bytes) const;
    unsigned covering_slot(uint32_t file,unsigned bytes) const;
    ObjectDmaIo io_{};uint32_t file_bytes_=0,epoch_=1,generation_=0,retired_=0,order_=0;
    unsigned first_=0,end_=0,slice_=8192,transfers_=0,transferred_=0;bool started_=false,busy_=false;unsigned usb_inflight_=0;
    // Slots given this epoch's frame use: the per-frame passes (submitted, frame_state, retries) visit these
    // instead of the whole table, whose 16 KB in PSRAM were ~8% of the render's data-cache misses. A slot can
    // appear twice after an erase; every visit still checks used==epoch_.
    uint16_t epoch_slots_[slots]{};unsigned epoch_count_=0;bool epoch_overflow_=false;
    void epoch_add(unsigned slot){if(epoch_count_<slots)epoch_slots_[epoch_count_++]=uint16_t(slot);else epoch_overflow_=true;}
    void epoch_reset(){epoch_count_=0;epoch_overflow_=false;}
    // f(slot) returns true to stop.
    template<class F> void for_epoch(F f)const{
        if(epoch_overflow_){for(unsigned i=0;i<active_end_;++i)if(entries_[i].used==epoch_&&f(i))return;return;}
        for(unsigned k=0;k<epoch_count_;++k){const unsigned i=epoch_slots_[k];if(entries_[i].used==epoch_&&f(i))return;}
    }
    unsigned progress_=0;
    char idle_reason_=0;
public:
    // Диагностика оборота RAM_G: банков у показанного кадра (сумма/максимум/кадров) и требования
    // кадра по возрасту вытеснения в показанных кадрах: <60, <300, старше, впервые. Сбрасывает.
    void diag(unsigned out[7]);
    // Evictions of loaded banks since the last call, by cause: [0] a captured/transition prefetch took a cold bank,
    // [1] a frame's demand freed a span, [2] all descriptors were in use; [3] loaded banks now, [4] their 512-byte
    // pages, [5] pages of the whole pool, [6] loads of banks evicted less than MS_DMA_HEAT_AGE shown frames
    // before, [7] loaded banks that are hot now (MS_DMA_HEAT). Resets the counts.
    void evictions(unsigned out[8]);
    // What fills RAM_G now, in 512-byte pages of loaded banks: [0..3] by retention (normal, until used, transition,
    // scene), [4] loaded ahead and not drawn yet, [5] shown in the last 300 shown frames, [6] not shown for 1200
    // shown frames or never, [7] pages of banks still loading; [8] pages of loaded banks whose DAT range overlaps
    // another loaded bank, [9] such pairs, [10] pages in 16 KiB entries, [11] in 32 KiB entries, [12] other sizes.
    void composition(unsigned out[13]);
    // RAM_G thrash: the frames' own banks come back within 60 shown frames of their eviction, on
    // average once per shown frame or more (mission 1 boss). Off again below one in four.
    bool thrashing() const;
private:
    unsigned recent_reloads_=0,reload_ema_=0;bool thrashing_=false;
    unsigned evict_reason_=3,evictions_[4]{};
    unsigned diag_pages_sum_=0,diag_pages_max_=0,diag_frames_=0,diag_age_[4]{};
    uint32_t evicted_at_[2048]{};
    // Reuse heat per bank (same key as evicted_at_): +1 when a bank comes back soon after its eviction, up to 3.
    // MS_DMA_HEAT keeps hot banks out of reach of predictions and behind cold ones for demand.
    uint8_t heat_[2048]{};
    unsigned reloads_=0;
    static unsigned age_key(uint32_t file);
    unsigned heat(const Entry& e) const;
    uint32_t next_files_[2]={UINT32_MAX,UINT32_MAX};
    bool due_soon(uint32_t file) const{return file==next_files_[0]||file==next_files_[1];}
    uint32_t last_background_generation_=UINT32_MAX;
    unsigned active_end_=0,shared_warms_=0;
    unsigned prefetched_=0,prefetch_hits_=0;
    unsigned captured_reclaims_=0,captured_reclaim_hits_=0;
    bool allocation_blocked_=false,blocked_until_swap_=false;
    unsigned impossible_frames_=0;
    BlockedLayout blocked_layout_{};
    bool fits_after_io(unsigned need);
    ObjectReady acquire(uint32_t,unsigned,uint32_t&,unsigned,bool,Prefetch mode=Prefetch::none,bool raw=false);
    bool protected_entry(const Entry&)const;
    unsigned reclaimable_span(unsigned need) const;
    unsigned copy_bytes(const Entry&) const;
    bool needs_warm(const Entry&)const;
    // A whole packed bank whose Evo page needs no warm: it can share an exchange with others.
    bool batchable(const Entry&,unsigned bytes)const;
    // Evo pages of packed streams read recently (warm or E6). Evo keeps far more pages than this, so
    // a bank on such a page skips its warm round trip; on a rare miss E6 itself reads the page.
    static constexpr unsigned recent_limit=48;
    uint32_t recent_pages_[recent_limit]{};unsigned recent_next_=0;
    bool recently_read(uint32_t page)const{for(auto p:recent_pages_)if(p==page)return true;return false;}
    void mark_read(uint32_t page){if(page&&!recently_read(page)){recent_pages_[recent_next_]=page;recent_next_=(recent_next_+1)%recent_limit;}}
    void erase(unsigned);
};
}
