// SPDX-License-Identifier: MIT
#pragma once
#include "zm_app.h"
#include <atomic>
namespace mslug {
// One serialized E4 channel shared by loading, graphics and sound workers.
class FileChannel {
public:
    bool start(const zm_core_t* core, uint32_t file_bytes);
    bool read(uint32_t offset, void* destination, unsigned bytes);
    int fragment(const uint8_t* packet, uint16_t bytes);
    bool graphics(uint32_t offset,uint32_t ramg,unsigned bytes);
    // The launcher feeds one zlib-compressed 32 KiB bank directly to SLOT1.
    // The caller serializes any other command FIFO producer through resync.
    // output: RAM_G bytes the stream inflates to (32768, or 8192 for a split bank).
    bool graphics_packed(uint32_t offset,uint32_t ramg,unsigned stored,unsigned stream,unsigned output=32768);
    // Up to batch_limit packed streams in one E6 exchange: 2+12*5 = 62 bytes, the largest ESP event is 63
    // (firmware kMaxEventPayload). The exchange costs ~9 ms on the board and each stream in it ~2 ms, so
    // banks queued together share it. done = streams that reached RAM_G, in order (all when it returns true).
    struct PackedStream {uint32_t offset,ramg;unsigned stored,stream,output;};
    static constexpr unsigned batch_limit=5;
    static_assert(2+12*batch_limit<=63,"one E6 request must fit one ESP event (63 bytes)");
    bool graphics_batch(const PackedStream* streams,unsigned count,unsigned& done);
    bool warm_graphics(uint32_t offset);
    // Configure before starting the graphics worker. The renderer holds the
    // same mutex until BL616 RAM_G memory commands have actually completed.
    void graphics_mutex(void* mutex) { graphics_mutex_ = mutex; }
    int graphics_reply(const uint8_t* packet,uint16_t bytes);
    // The last E6: 0 done, 1..15 the launcher's status (2: RAM_CMD was in
    // use), 254 no answer in 10 s, 255 the request was not sent.
    unsigned graphics_status() const { return graphics_status_; }
    void cancel(); // wake read and revoke the destination before its owner frees it
    bool pending() const{return awaiting_.load(std::memory_order_relaxed);}
    // Секторы из списка (по возрастанию) читаются из раздела HOT: он закреплён
    // в ОЗУ Evo. Сам список принадлежит владельцу и живёт дольше канала.
    void hot_map(const uint32_t* sectors, unsigned count, uint32_t hot_offset) { hot_ = sectors; hot_count_ = count; hot_offset_ = hot_offset; }
    unsigned hot_bytes() const { return hot_read_; }
    unsigned cold_bytes() const { return cold_read_; }
    void watch_resident_sound(uint32_t first,unsigned bytes){
        sound_end_=first+bytes;sound_begin_.store(first,std::memory_order_release);
    }
    unsigned sound_file_reads()const{return sound_reads_.load(std::memory_order_relaxed);}
    // gfx_calls: streams (banks) sent by E6; gfx_exchanges: E6 exchanges that carried them; gfx_hist:
    // exchanges by total time <5, <8, <12, >=12 ms.
    // z_dma, z_space, z_fill: launcher counters of the E6 streams: DMA busy polls (49 T), polls of the
    // FIFO space while BL616 inflates, SD sectors read into the Evo cache.
    struct Stats {uint32_t read_calls,read_bytes,read_ms,read_wait_ms,gfx_calls,gfx_bytes,gfx_ms,gfx_wait_ms,warm_calls,warm_ms,gfx_exchanges,gfx_hist[4],z_dma,z_space,z_fill;};
    Stats statistics()const{return {read_calls_.load(),read_bytes_.load(),read_ms_.load(),read_wait_ms_.load(),gfx_calls_.load(),gfx_bytes_.load(),gfx_ms_.load(),gfx_wait_ms_.load(),warm_calls_.load(),warm_ms_.load(),
                                    gfx_exchanges_.load(),{gfx_hist_[0].load(),gfx_hist_[1].load(),gfx_hist_[2].load(),gfx_hist_[3].load()},
                                    z_dma_.load(),z_space_.load(),z_fill_.load()};}
    // A plain E4 reply (no offset header) is one launcher packet: PUT_DATA in launcher/mslug.asm.
    static constexpr unsigned plain_limit=792;
    static bool read_callback(void* self, uint32_t offset, uint8_t* out, unsigned bytes) {
        return static_cast<FileChannel*>(self)->read(offset, out, bytes);
    }
private:
    bool transfer(uint32_t offset, void* destination, unsigned bytes);
    bool graphics_transfer(uint32_t offset,uint32_t ramg,unsigned bytes,bool warm=false,unsigned stream=0,unsigned output=32768);
    // One E6 exchange: request[0..1] receives the sequence number. streams: banks it carries (0 = warm).
    bool graphics_exchange(uint8_t* request,unsigned size,unsigned streams,unsigned bytes);
    bool direct(uint32_t offset, uint8_t* destination, unsigned bytes);
    int hot_find(uint32_t sector) const;
    const uint32_t* hot_ = nullptr;
    unsigned hot_count_ = 0, hot_read_ = 0, cold_read_ = 0;
    uint32_t hot_offset_ = 0;
    std::atomic<uint32_t> sound_begin_{0},sound_reads_{0};
    uint32_t sound_end_=0;
    const zm_core_t* core_ = nullptr;
    void* mutex_ = nullptr;
    void* serial_ = nullptr;
    void* graphics_mutex_ = nullptr;
    void* signal_ = nullptr;
    uint32_t size_ = 0;
    uint16_t id_ = 0;
    unsigned wanted_ = 0, received_ = 0;
    uint8_t* destination_ = nullptr;
    std::atomic<bool> awaiting_{false};
    std::atomic<bool> running_{false};
    bool graphics_pending_=false,graphics_ok_=false;
    uint8_t graphics_status_=0,graphics_failed_at_=0;
    std::atomic<uint32_t> read_calls_{0},read_bytes_{0},read_ms_{0},read_wait_ms_{0};
    std::atomic<uint32_t> gfx_calls_{0},gfx_bytes_{0},gfx_ms_{0},gfx_wait_ms_{0};
    std::atomic<uint32_t> warm_calls_{0},warm_ms_{0};
    std::atomic<uint32_t> gfx_exchanges_{0},gfx_hist_[4]{};
    std::atomic<uint32_t> z_dma_{0},z_space_{0},z_fill_{0};unsigned graphics_streams_=0;
};
}
