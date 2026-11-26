// SPDX-License-Identifier: MIT
#include "file_channel.h"
#include <cstring>
#ifndef MS_LINK_TRACE
#define MS_LINK_TRACE 0
#endif
namespace mslug {
static unsigned u16(const uint8_t* p) { return p[0] | unsigned(p[1]) << 8; }
static void w16(uint8_t* p, unsigned n) { p[0] = n; p[1] = n >> 8; }
static void w32(uint8_t* p, uint32_t n) { w16(p, n); w16(p + 2, n >> 16); }
bool FileChannel::start(const zm_core_t* core, uint32_t bytes) {
    if (core_ || !core || !bytes || core->abi_major != 1 ||
        core->size < offsetof(zm_core_t, event) + sizeof(core->event) ||
        !core->mutex_create || !core->mutex_lock || !core->mutex_unlock ||
        !core->signal_create || !core->signal_give || !core->signal_wait ||
        !core->event || !core->reply || !core->millis) return false;
    core_ = core; size_ = bytes;
    mutex_ = core_->mutex_create(); serial_ = core_->mutex_create(); signal_ = core_->signal_create();
    if (!mutex_ || !serial_ || !signal_) return false;
    running_.store(true, std::memory_order_release); return true;
}
void FileChannel::cancel() {
    running_.store(false, std::memory_order_release);
    if (!mutex_) return;
    core_->mutex_lock(mutex_); awaiting_ = false;graphics_pending_=false; destination_ = nullptr; received_ = 0;
    core_->mutex_unlock(mutex_); if (signal_) core_->signal_give(signal_);
}
int FileChannel::hot_find(uint32_t sector) const {
    unsigned lo = 0, hi = hot_count_;
    while (lo < hi) { unsigned mid = (lo + hi) / 2; if (hot_[mid] < sector) lo = mid + 1; else hi = mid; }
    return lo < hot_count_ && hot_[lo] == sector ? int(lo) : -1;
}
bool FileChannel::read(uint32_t offset, void* out, unsigned bytes) {
    if (!running_.load(std::memory_order_acquire) || !out || !bytes || offset > size_ || bytes > size_ - offset)
        return false;
    const uint32_t sound_start=sound_begin_.load(std::memory_order_acquire);
    if(sound_start&&offset<sound_end_&&offset+bytes>sound_start)sound_reads_.fetch_add(1,std::memory_order_relaxed);
    if (!hot_count_) return direct(offset, static_cast<uint8_t*>(out), bytes);
    // Перевод по секторам: горячий сектор берётся из HOT (ОЗУ Evo), прочие —
    // с прежнего места. Куски, идущие подряд и после перевода, — один запрос.
    auto* destination = static_cast<uint8_t*>(out);
    uint32_t run_from = 0; unsigned run_bytes = 0; uint8_t* run_out = destination; bool run_hot = false;
    int index = -2;
    while (bytes) {
        uint32_t sector = offset >> 9; unsigned within = offset & 511, piece = 512 - within;
        if (piece > bytes) piece = bytes;
        // Следующий горячий сектор подряд проверяется без поиска.
        if (index >= 0 && unsigned(index + 1) < hot_count_ && hot_[index + 1] == sector) ++index;
        else index = hot_find(sector);
        uint32_t from = index >= 0 ? hot_offset_ + uint32_t(index) * 512 + within : offset;
        if (run_bytes && from == run_from + run_bytes && run_bytes + piece <= 32768) run_bytes += piece;
        else {
            if (run_bytes && !direct(run_from, run_out, run_bytes)) return false;
            if (run_bytes) (run_hot ? hot_read_ : cold_read_) += run_bytes;
            run_from = from; run_bytes = piece; run_out = destination; run_hot = index >= 0;
        }
        offset += piece; destination += piece; bytes -= piece;
    }
    if (run_bytes && !direct(run_from, run_out, run_bytes)) return false;
    (run_hot ? hot_read_ : cold_read_) += run_bytes;
    return true;
}
bool FileChannel::direct(uint32_t offset, uint8_t* out, unsigned bytes) {
    auto* destination = out;
    bool ok = true;
    while (bytes && ok && running_.load(std::memory_order_acquire)) {
        unsigned part = bytes > 32768 ? 32768 : bytes;
        uint32_t queued=core_->millis();core_->mutex_lock(serial_);
        uint32_t began=core_->millis();read_wait_ms_.fetch_add(began-queued);
        ok = transfer(offset, destination, part);
        read_ms_.fetch_add(core_->millis()-began);read_calls_.fetch_add(1);read_bytes_.fetch_add(part);
#if MS_LINK_TRACE
        // E4 for the link trace: start, ms, bytes, DAT offset (the sound region tells music/effects).
        core_->log("MS LT R %u %u %u %08X", unsigned(began), unsigned(core_->millis()-began), part, unsigned(offset));
#endif
        core_->mutex_unlock(serial_);
        bytes -= part; offset += part; destination += part;
    }
    return ok && !bytes && running_.load(std::memory_order_acquire);
}
bool FileChannel::transfer(uint32_t offset, void* out, unsigned bytes) {
    if (!running_.load(std::memory_order_acquire)) return false;
    uint8_t request[8];
    core_->mutex_lock(mutex_);
    if (!running_.load(std::memory_order_acquire)) { core_->mutex_unlock(mutex_); return false; }
    ++id_; wanted_ = bytes; received_ = 0; destination_ = static_cast<uint8_t*>(out); awaiting_ = true;
    w16(request, id_); w32(request + 2, offset); w16(request + 6, bytes);
    core_->mutex_unlock(mutex_);
    if (core_->event(0xe4, request, sizeof(request), 1000) != ZM_OK) {
        core_->mutex_lock(mutex_); awaiting_ = false; destination_ = nullptr;
        core_->mutex_unlock(mutex_); return false;
    }
    uint32_t began = core_->millis();
    for (;;) {
        core_->signal_wait(signal_, 10);
        core_->mutex_lock(mutex_);
        bool done = !awaiting_;
        bool ok = done && received_ == wanted_ && running_.load(std::memory_order_acquire);
        if (!running_.load(std::memory_order_acquire) || uint32_t(core_->millis() - began) > 10000) {
            awaiting_ = false; destination_ = nullptr; done = true; ok = false;
        }
        core_->mutex_unlock(mutex_);
        if (done) return ok;
    }
}
int FileChannel::fragment(const uint8_t* packet, uint16_t bytes) {
    if (!core_ || !mutex_ || !signal_) return ZM_ERROR;
    uint8_t ok = 0; bool complete = false;
    core_->mutex_lock(mutex_);
    if (packet && bytes >= 4 && awaiting_ && destination_ && u16(packet) == id_) {
        unsigned header = wanted_ > plain_limit ? 6 : 4;
        unsigned at = 0, count = 0;
        if (bytes >= header) {
            at = header == 6 ? u16(packet + 2) : 0;
            count = u16(packet + header - 2);
            if (bytes == header + count && at <= received_ && count <= wanted_ - at) {
                if (at == received_) {
                    std::memcpy(destination_ + at, packet + header, count);
                    received_ += count; ok = 1;
                    complete = received_ == wanted_ || !count;
                } else if (count <= received_ - at &&
                           !std::memcmp(destination_ + at, packet + header, count)) ok = 1;
            }
        }
    }
    // Final F1 is enqueued before the waiting worker can issue another E4.
    int result = ZM_OK;
    if (complete || !ok) result = core_->reply(0xf1, &ok, 1);
    if (complete && result == ZM_OK) { awaiting_ = false; destination_ = nullptr; }
    core_->mutex_unlock(mutex_);
    if (complete && result == ZM_OK) core_->signal_give(signal_);
    return result;
}
bool FileChannel::graphics(uint32_t offset,uint32_t ramg,unsigned bytes){
    if(!bytes||((offset|bytes)&511)||(ramg&3)||ramg>0x300000||bytes>0x300000-ramg||offset>size_||bytes>size_-offset)return false;
    uint32_t from=0,target=ramg;unsigned run=0;
    while(bytes){int hot=hot_find(offset>>9);uint32_t source=hot>=0?hot_offset_+unsigned(hot)*512:offset;
        if(run&&(source!=from+run||run==32768)){
            if(!graphics_transfer(from,target,run))return false;
            target+=run;run=0;
        }
        if(!run)from=source;
        run+=512;offset+=512;bytes-=512;
    }
    return !run||graphics_transfer(from,target,run);
}
bool FileChannel::graphics_packed(uint32_t offset,uint32_t ramg,unsigned stored,unsigned stream,unsigned output){
    constexpr unsigned page_bytes=16384;
    if(!stream||(stream&3)||stream>stored||(!output||(output&511)||output>65024)||
       stored>page_bytes-(offset&(page_bytes-1))||ramg>0x300000-output)return false;
    return graphics_transfer(offset,ramg,stored,false,stream,output);
}
bool FileChannel::warm_graphics(uint32_t offset){
    if((offset&16383)||offset>size_||16384>size_-offset)return false;
    // HOT data is warmed by the loader at its remapped location.
    for(unsigned i=0;i<32;++i)if(hot_find((offset>>9)+i)>=0)return true;
    return graphics_transfer(offset,0,16384,true);
}
bool FileChannel::graphics_transfer(uint32_t offset,uint32_t ramg,unsigned bytes,bool warm,unsigned stream,unsigned output){
    if(!running_.load()||!bytes||((offset|bytes)&511)||(ramg&3)||offset>size_||bytes>size_-offset||ramg>0x300000||bytes>0x300000-ramg||bytes>65024)return false;
    uint8_t request[14];w32(request+2,offset);
    if(warm)w16(request+6,bytes);
    // Packed: the top byte of the RAM_G address is the inflated size / 256 (0 = 32 KiB, the older loaders' size).
    else{w32(request+6,stream&&output!=32768?ramg|(uint32_t(output>>8)<<24):ramg);w16(request+10,bytes);}
    if(stream)w16(request+12,stream);
    return graphics_exchange(request,warm?8:stream?14:12,warm?0:1,stream?stream:bytes);
}
bool FileChannel::graphics_batch(const PackedStream* streams,unsigned count,unsigned& done){
    constexpr unsigned page_bytes=16384;
    done=0;
    if(!running_.load()||!count||count>batch_limit)return false;
    // [seq, count x (DAT offset, RAM_G | size/256 << 24, stored, stream)]: the launcher's 14-byte form, repeated.
    uint8_t request[2+12*batch_limit];unsigned bytes=0;
    for(unsigned i=0;i<count;++i){
        const auto& s=streams[i];uint8_t* e=request+2+12*i;
        if(!s.stream||(s.stream&3)||s.stream>s.stored||(!s.output||(s.output&511)||s.output>65024)||
           ((s.offset|s.stored)&511)||s.offset>size_||s.stored>size_-s.offset||
           s.stored>page_bytes-(s.offset&(page_bytes-1))||(s.ramg&3)||s.ramg>0x300000-s.output)return false;
        w32(e,s.offset);w32(e+4,s.output!=32768?s.ramg|(uint32_t(s.output>>8)<<24):s.ramg);w16(e+8,s.stored);w16(e+10,s.stream);
        bytes+=s.stream;
    }
    const bool ok=graphics_exchange(request,2+12*count,count,bytes);
    core_->mutex_lock(mutex_);
    done=ok?count:graphics_failed_at_<count?graphics_failed_at_:0;
    core_->mutex_unlock(mutex_);
    return ok;
}
bool FileChannel::graphics_exchange(uint8_t* request,unsigned size,unsigned streams,unsigned bytes){
    const bool warm=!streams;
    uint32_t queued=core_->millis();
    struct GraphicsLock {
        const zm_core_t* core;void* mutex;
        GraphicsLock(const zm_core_t* c,void* m):core(c),mutex(m){if(mutex)core->mutex_lock(mutex);}
        ~GraphicsLock(){if(mutex)core->mutex_unlock(mutex);}
    } graphics_lock(core_,warm?nullptr:graphics_mutex_);
    // Waiting for BL616's RAM_G writes must leave the file channel available
    // to ordinary E4 reads. No other path acquires this pair of locks.
    core_->mutex_lock(serial_);
    if(!running_.load()){core_->mutex_unlock(serial_);return false;}
    uint32_t began=core_->millis();if(!warm)gfx_wait_ms_.fetch_add(began-queued);
    struct Account {
        FileChannel& self;uint32_t began;unsigned bytes,streams;
        ~Account(){
            const unsigned elapsed=self.core_->millis()-began;
            if(!streams){self.warm_ms_.fetch_add(elapsed);self.warm_calls_.fetch_add(1);}
            else{self.gfx_ms_.fetch_add(elapsed);self.gfx_calls_.fetch_add(streams);self.gfx_bytes_.fetch_add(bytes);
                 self.gfx_exchanges_.fetch_add(1);self.gfx_hist_[elapsed<5?0:elapsed<8?1:elapsed<12?2:3].fetch_add(1);}
        }
    } account{*this,began,bytes,streams};
    core_->mutex_lock(mutex_);
    ++id_;w16(request,id_);
    graphics_ok_=false;graphics_pending_=true;graphics_status_=255;graphics_failed_at_=0;graphics_streams_=streams;core_->mutex_unlock(mutex_);
    bool sent=core_->event(0xe6,request,uint16_t(size),1000)==ZM_OK;
    if(sent){core_->mutex_lock(mutex_);if(graphics_pending_)graphics_status_=254;core_->mutex_unlock(mutex_);}
    began=core_->millis();
    for(;sent;){core_->signal_wait(signal_,10);core_->mutex_lock(mutex_);
        bool stop=!running_.load()||uint32_t(core_->millis()-began)>10000;
        bool done=!graphics_pending_||stop;bool ok=!stop&&graphics_ok_;
        if(done)graphics_pending_=false;
        core_->mutex_unlock(mutex_);
        if(done){core_->mutex_unlock(serial_);return ok;}
    }
    core_->mutex_lock(mutex_);graphics_pending_=false;core_->mutex_unlock(mutex_);core_->mutex_unlock(serial_);return false;
}
int FileChannel::graphics_reply(const uint8_t* p,uint16_t n){
    if(!core_||!mutex_)return ZM_ERROR;
    uint8_t accepted=0;bool done=false;
    core_->mutex_lock(mutex_);
    if(p&&(n==3||n==8)&&graphics_pending_&&running_.load()&&u16(p)==id_){accepted=1;done=true;graphics_ok_=p[2]==0;graphics_status_=p[2];graphics_failed_at_=p[2]>>4;
        if(n==8&&graphics_streams_){z_dma_.fetch_add(u16(p+3));z_space_.fetch_add(u16(p+5));z_fill_.fetch_add(p[7]);}}
    // Подтверждение уходит до разблокировки следующего E4/E6.
    int result=core_->reply(0xf7,&accepted,1);
    if(done&&result==ZM_OK)graphics_pending_=false;
    core_->mutex_unlock(mutex_);if(done&&result==ZM_OK)core_->signal_give(signal_);return result;
}
}
