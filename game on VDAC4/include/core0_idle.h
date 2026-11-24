// SPDX-License-Identifier: MIT
#pragma once
#include "zm_app.h"
#include <atomic>
#include <cstdint>

namespace mslug {
// One logic task opens a common idle window; its two higher-priority peers
// join at lock-free work boundaries. All three tasks are pinned to CPU0.
class Core0Idle {
public:
    enum : unsigned { open=1, audio=2, assets=4 };
    static constexpr unsigned interval_ms=250, quiet_ms=2, limit_ms=8;

    void reset(uint32_t now){last_window_=now; state_.store(0);}
    bool due(uint32_t now) const {return now-last_window_>=interval_ms;}

    // Returns the bits of peers which woke and joined. An already-blocked
    // peer needs no acknowledgement. No task holds a transport or PCM lock.
    unsigned pause(const zm_core_t& core,uint32_t now){
        last_window_=now;
        began_.store(now,std::memory_order_relaxed);
        state_.store(open,std::memory_order_release);
        unsigned joined=open;
        for(;;){
            core.delay(quiet_ms);
            const unsigned peers=state_.load(std::memory_order_acquire);
            // A peer may have returned from an older I/O operation. Give
            // IDLE0 two more ticks from its first arrival at this boundary.
            if(peers==joined || core.millis()-now>=limit_ms)break;
            joined=peers;
        }
        return state_.exchange(0,std::memory_order_acq_rel);
    }

    void join(const zm_core_t& core,unsigned role){
        if(!(state_.load(std::memory_order_acquire)&open))return;
        const uint32_t start=began_.load(std::memory_order_relaxed);
        unsigned elapsed=core.millis()-start;
        if(elapsed>=limit_ms)return;
        state_.fetch_or(role,std::memory_order_acq_rel);
        do {
            const unsigned left=limit_ms-elapsed;
            core.delay(left<quiet_ms?left:quiet_ms);
            elapsed=core.millis()-start;
        } while(elapsed<limit_ms && (state_.load(std::memory_order_acquire)&open));
    }
private:
    uint32_t last_window_=0; // logic task only
    std::atomic<uint32_t> began_{0};
    std::atomic<unsigned> state_{0};
};
}
