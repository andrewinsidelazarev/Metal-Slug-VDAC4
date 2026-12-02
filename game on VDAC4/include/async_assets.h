// SPDX-License-Identifier: MIT
// Bounded SD block cache. Rendering only requests/pins/views; worker_step does I/O.
#pragma once
#include <cstddef>
#include <cstdint>

namespace mslug {
enum class AssetStatus { pending, ready, busy, failed, invalid };
struct AssetLock {
    void* context;
    void (*lock)(void*);
    void (*unlock)(void*);
};
struct AssetReader {
    void* context;
    // May block on SD. Called only by the I/O worker, with no cache lock held.
    bool (*read_at)(void*, uint32_t offset, uint8_t* destination, unsigned bytes);
};
struct AssetFrame { uint32_t serial = 0; };

class AsyncAssets {
public:
    // Same block size / packed-cache budget as R-Type VDAC4: DMA-friendly 2 KiB.
    static constexpr unsigned block_bytes = 2048;
    static constexpr unsigned max_blocks = 512;
    static constexpr unsigned frame_slots = 3;
    static constexpr uint8_t stream_priority = 253, demand_priority = 255;
    // One read takes up to this many consecutive blocks that were requested (queued), e.g. the new 16 KiB of
    // the music window. Blocks nobody asked for are read ahead only up to read_ahead. On the board an E4 costs
    // ~24 ms plus ~1.3 ms/KiB (k18 self-test: 12 KiB 37-41 ms, 3 x 4 KiB 87 ms), so 4 KiB reads of IMA music
    // (43 KB/s) took ~320 ms of every second of the Z80 link.
    static constexpr unsigned queued_burst = 8;
    AsyncAssets(uint8_t* storage, unsigned blocks, uint32_t file_bytes,
                AssetLock lock, AssetReader reader,unsigned read_ahead=1);
    ~AsyncAssets();
    bool valid()const{return count_!=0;}
    AsyncAssets(const AsyncAssets&) = delete;
    AsyncAssets& operator=(const AsyncAssets&) = delete;

    AssetFrame begin_frame(); // serial == 0: all three generations are occupied
    AssetStatus request(AssetFrame frame, uint32_t block, uint8_t priority = 0);
    AssetStatus hint(uint32_t block,uint8_t priority=254); // nonblocking, no generation pin
    AssetStatus status(AssetFrame frame);
    // Pointer remains valid until release_frame(frame), including during SD work.
    const uint8_t* view(AssetFrame frame, uint32_t block);
    bool release_frame(AssetFrame frame);
    // Bytes the caller found corrupt (the Z80 link carries media blocks without a checksum): forget the
    // block so the next request reads it again. A pinned or in-flight block stays; false then.
    bool drop(uint32_t block);
    bool worker_step(); // exactly one transfer; false means no pending work
    bool worker_step(uint8_t minimum_priority);

private:
    enum class State : uint8_t { empty, queued, reading, ready, failed };
    struct Block {
        uint32_t key = 0, age = 0;
        uint8_t pins = 0, priority = 0;
        State state = State::empty;
        uint8_t hinted=0;
    };
    struct Guard {
        AssetLock& lock;
        explicit Guard(AssetLock& value) : lock(value) { lock.lock(lock.context); }
        ~Guard() { lock.unlock(lock.context); }
    };
    int frame_index(AssetFrame frame) const;
    AssetStatus acquire(AssetFrame,uint32_t,uint8_t,bool hint);
    uint8_t* storage_;
    unsigned count_;
    unsigned read_ahead_;
    uint32_t size_, serial_ = 0, clock_ = 0;
    AssetLock lock_;
    AssetReader reader_;
    uint32_t frames_[frame_slots] = {};
    Block blocks_[max_blocks];
    uint8_t* burst_=nullptr;
};
} // namespace mslug
