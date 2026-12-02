// SPDX-License-Identifier: MIT
#include "vdac4_asset_worker.h"
#include <new>
namespace mslug {
void Vdac4AssetWorker::lock(void* p) {
    auto& self = *static_cast<Vdac4AssetWorker*>(p);
    self.core_->mutex_lock(self.mutex_);
}
void Vdac4AssetWorker::unlock(void* p) {
    auto& self = *static_cast<Vdac4AssetWorker*>(p);
    self.core_->mutex_unlock(self.mutex_);
}
bool Vdac4AssetWorker::start(const zm_core_t* core, uint32_t file_bytes,
                            AssetReader reader, unsigned blocks, int cpu,BackgroundWork work,uint32_t stack) {
    if (core_ || !core || core->abi_major != ZM_APP_ABI_MAJOR ||
        core->size < offsetof(zm_core_t, signal_wait) + sizeof(core->signal_wait) ||
        !reader.read_at || !blocks || blocks > AsyncAssets::max_blocks ||
        !file_bytes || cpu < -1 || cpu > 1) return false;
    if (!core->alloc || !core->free || !core->mutex_create || !core->mutex_lock ||
        !core->mutex_unlock || !core->signal_create || !core->signal_give ||
        !core->signal_wait || !core->task_start || !core->delay || !core->millis) return false;
    core_ = core;
    work_=work;
    mutex_ = core_->mutex_create(); signal_ = core_->signal_create();
    storage_ = static_cast<uint8_t*>(core_->alloc(blocks * AsyncAssets::block_bytes, ZM_MEM_PSRAM));
    if (!mutex_ || !signal_ || !storage_) {
        if (storage_) core_->free(storage_);
        storage_ = nullptr;
        return false;
    }
    cache_ = new (cache_memory_) AsyncAssets(storage_, blocks, file_bytes,
                                            {this, lock, unlock}, reader,4);
    if(!cache_->valid()){
        cache_->~AsyncAssets();cache_=nullptr;
        core_->free(storage_);storage_=nullptr;return false;
    }
    running_.store(true); finished_.store(false);
    if (core_->task_start(run, this, stack, 4, static_cast<int8_t>(cpu)) != ZM_OK) {
        running_.store(false); finished_.store(true);
        cache_->~AsyncAssets(); cache_ = nullptr;
        core_->free(storage_); storage_ = nullptr;
        return false;
    }
    return true;
}
void Vdac4AssetWorker::run(void* p) {
    auto& self = *static_cast<Vdac4AssetWorker*>(p);
    uint32_t yielded=self.core_->millis();
    while (self.running_.load(std::memory_order_acquire)) {
        // Drain music and effect demand and lookahead ahead of graphics.
        bool worked=self.cache_->worker_step(AsyncAssets::stream_priority);
        if(!worked && self.work_.before_work)self.work_.before_work();
        if(!worked)worked=self.work_.step&&self.work_.step(self.work_.context);
        if(!worked)worked=self.cache_->worker_step();
        if(!worked){
            // Idle: the logic task had this core while we waited. New work found
            // on wake-up starts at once instead of after a 1 ms yield.
            const uint32_t idle_from=self.core_->millis();
            self.core_->signal_wait(self.signal_,10);
            yielded=self.core_->millis();
            if(self.work_.idle)self.work_.idle('I',idle_from,yielded-idle_from);
            continue;
        }
        uint32_t now=self.core_->millis();
        if(now-yielded>=3&&self.work_.urgent&&self.work_.urgent())yielded=now;
        else if(now-yielded>=3){
            self.core_->delay(1);
            yielded=self.core_->millis();
            self.yield_ms_.fetch_add(yielded-now,std::memory_order_relaxed);
            if(self.work_.idle)self.work_.idle('Y',now,yielded-now);
        }
    }
    self.finished_.store(true, std::memory_order_release);
}
AssetStatus Vdac4AssetWorker::request(AssetFrame frame, uint32_t block, uint8_t priority) {
    if (!cache_ || !running_.load(std::memory_order_acquire)) return AssetStatus::invalid;
    AssetStatus result = cache_->request(frame, block, priority);
    if (result == AssetStatus::pending) core_->signal_give(signal_);
    return result;
}
AssetStatus Vdac4AssetWorker::hint(uint32_t block,uint8_t priority){
    if(!cache_||!running_.load(std::memory_order_acquire))return AssetStatus::invalid;
    auto result=cache_->hint(block,priority);if(result==AssetStatus::pending)core_->signal_give(signal_);return result;
}
void Vdac4AssetWorker::stop() {
    if (!core_ || !cache_) return;
    running_.store(false, std::memory_order_release);
    core_->signal_give(signal_);
    while (!finished_.load(std::memory_order_acquire)) core_->delay(1);
    cache_->~AsyncAssets(); cache_ = nullptr;
    core_->free(storage_); storage_ = nullptr;
    // SDK tracks mutexes/signals until application unload; no destroy API.
}
}
