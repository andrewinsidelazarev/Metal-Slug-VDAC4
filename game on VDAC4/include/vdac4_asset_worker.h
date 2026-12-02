// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"
#include "zm_app.h"
#include <atomic>

namespace mslug {
// One background consumer owns the SD reader; the render task never calls it.
// The transport read_at callback must support cancellation before stop().
class Vdac4AssetWorker {
public:
    struct BackgroundWork {
        void* context=nullptr;
        bool (*step)(void*)=nullptr;
        void (*before_work)()=nullptr;
        // Link trace: every wait of the worker, kind I (nothing to do) or Y (its periodic delay(1)).
        void (*idle)(char kind,uint32_t began_ms,uint32_t ms)=nullptr;
        // True while the renderer waits for loads: skip the periodic delay(1). The worker blocks on every
        // Evo exchange anyway, and each 1 ms yield left the link idle (~11% of a bank wait in the emulator).
        bool (*urgent)()=nullptr;
    };
    bool start(const zm_core_t* core, uint32_t file_bytes, AssetReader reader,
               unsigned blocks = AsyncAssets::max_blocks, int cpu = 0,
               BackgroundWork work = {nullptr,nullptr,nullptr,nullptr,nullptr},
               uint32_t stack = 4096);   // task_start stack_bytes, flags included (ZM_TASK_STACK_PSRAM_FIRST)
    void wake() {if(core_&&signal_)core_->signal_give(signal_);}
    void stop(); // join before the application/transport is destroyed
    AssetFrame begin_frame() { return cache_ ? cache_->begin_frame() : AssetFrame{}; }
    AssetStatus request(AssetFrame frame, uint32_t block, uint8_t priority = 0);
    AssetStatus hint(uint32_t block,uint8_t priority=254);
    AssetStatus status(AssetFrame frame) { return cache_ ? cache_->status(frame) : AssetStatus::invalid; }
    const uint8_t* view(AssetFrame frame, uint32_t block) { return cache_ ? cache_->view(frame, block) : nullptr; }
    bool release_frame(AssetFrame frame) { return cache_ && cache_->release_frame(frame); }
    bool drop(uint32_t block) { return cache_ && cache_->drop(block); }
    // Milliseconds the worker spent in its periodic delay(1) since the last call.
    unsigned take_yield_ms() { return yield_ms_.exchange(0, std::memory_order_relaxed); }
private:
    static void run(void* self);
    static void lock(void* self);
    static void unlock(void* self);
    const zm_core_t* core_ = nullptr;
    void* mutex_ = nullptr;
    void* signal_ = nullptr;
    uint8_t* storage_ = nullptr;
    AsyncAssets* cache_ = nullptr;
    BackgroundWork work_{};
    alignas(AsyncAssets) uint8_t cache_memory_[sizeof(AsyncAssets)]{};
    std::atomic<bool> running_{false}, finished_{true};
    std::atomic<uint32_t> yield_ms_{0};
};
}
