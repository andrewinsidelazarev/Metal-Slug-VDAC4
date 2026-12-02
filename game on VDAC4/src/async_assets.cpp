// SPDX-License-Identifier: MIT
#include "async_assets.h"
#include <cstring>
#include <cstdlib>

namespace mslug {
AsyncAssets::AsyncAssets(uint8_t* storage, unsigned blocks, uint32_t file_bytes,
                         AssetLock lock, AssetReader reader,unsigned read_ahead)
    : storage_(storage), count_(blocks <= max_blocks ? blocks : 0),
      read_ahead_(read_ahead>=1&&read_ahead<=16?read_ahead:1),size_(file_bytes),lock_(lock), reader_(reader) {
    if (!storage_ || !lock_.lock || !lock_.unlock || !reader_.read_at) count_ = 0;
    if(count_){
        burst_=static_cast<uint8_t*>(std::malloc((read_ahead_>queued_burst?read_ahead_:queued_burst)*block_bytes));
        if(!burst_)count_=0;
    }
}
AsyncAssets::~AsyncAssets(){std::free(burst_);}

int AsyncAssets::frame_index(AssetFrame frame) const {
    if (frame.serial)
        for (unsigned i = 0; i < frame_slots; ++i)
            if (frames_[i] == frame.serial) return static_cast<int>(i);
    return -1;
}

AssetFrame AsyncAssets::begin_frame() {
    if (!count_) return {};
    Guard guard(lock_);
    for (unsigned i = 0; i < frame_slots; ++i) if (!frames_[i]) {
        // Do not wrap an ABA-sensitive frame ticket within one cache lifetime.
        if (serial_ == UINT32_MAX) return {};
        frames_[i] = ++serial_;
        return {serial_};
    }
    return {};
}

AssetStatus AsyncAssets::request(AssetFrame frame, uint32_t key, uint8_t priority) {
    return acquire(frame,key,priority,false);
}
AssetStatus AsyncAssets::hint(uint32_t key,uint8_t priority){return acquire({},key,priority,true);}
AssetStatus AsyncAssets::acquire(AssetFrame frame,uint32_t key,uint8_t priority,bool hint) {
    if (!count_ || key >= (uint64_t(size_) + block_bytes - 1) / block_bytes)
        return AssetStatus::invalid;
    Guard guard(lock_);
    int fi = hint?-1:frame_index(frame);
    if (!hint&&fi < 0) return AssetStatus::invalid;
    uint8_t pin=hint?0:uint8_t(1u<<fi);
    Block* candidate = nullptr;
    for (unsigned i = 0; i < count_; ++i) {
        Block& b = blocks_[i];
        if (b.state != State::empty && b.key == key) {
            b.pins |= pin;b.hinted=hint;
            if (priority > b.priority) b.priority = priority;
            b.age = ++clock_;
            return b.state == State::ready ? AssetStatus::ready :
                   b.state == State::failed ? AssetStatus::failed : AssetStatus::pending;
        }
        // In-flight destinations cannot be reused even after their frame cancels.
        if (b.pins || b.state == State::reading) continue;
        if (!candidate || b.state == State::empty ||
            (candidate->state != State::empty && int32_t(b.age - candidate->age) < 0))
            candidate = &b;
    }
    if (!candidate) return AssetStatus::busy;
    *candidate = {key, ++clock_, pin, priority, State::queued,uint8_t(hint)};
    return AssetStatus::pending;
}

AssetStatus AsyncAssets::status(AssetFrame frame) {
    if (!count_) return AssetStatus::invalid;
    Guard guard(lock_);
    int fi = frame_index(frame);
    if (fi < 0) return AssetStatus::invalid;
    bool pending = false;
    for (unsigned i = 0; i < count_; ++i) if (blocks_[i].pins & (1u << fi)) {
        if (blocks_[i].state == State::failed) return AssetStatus::failed;
        if (blocks_[i].state != State::ready) pending = true;
    }
    return pending ? AssetStatus::pending : AssetStatus::ready;
}

const uint8_t* AsyncAssets::view(AssetFrame frame, uint32_t key) {
    if (!count_) return nullptr;
    Guard guard(lock_);
    int fi = frame_index(frame);
    if (fi < 0) return nullptr;
    for (unsigned i = 0; i < count_; ++i)
        if (blocks_[i].key == key && blocks_[i].state == State::ready &&
            (blocks_[i].pins & (1u << fi))) return storage_ + i * block_bytes;
    return nullptr;
}

bool AsyncAssets::release_frame(AssetFrame frame) {
    if (!count_) return false;
    Guard guard(lock_);
    int fi = frame_index(frame);
    if (fi < 0) return false;
    for (unsigned i = 0; i < count_; ++i) {
        Block& b = blocks_[i];
        b.pins &= uint8_t(~(1u << fi));
        if (!b.pins && b.state == State::queued&&!b.hinted) b.state = State::empty;
    }
    frames_[fi] = 0;
    return true;
}

bool AsyncAssets::drop(uint32_t key) {
    if (!count_) return false;
    Guard guard(lock_);
    for (unsigned i = 0; i < count_; ++i) {
        Block& b = blocks_[i];
        if (b.state == State::empty || b.key != key) continue;
        // A queued block has no bytes yet: its read is still to come.
        if (b.state == State::queued) return true;
        if (b.pins || b.state == State::reading) return false;
        b.state = State::empty;
        return true;
    }
    return true;
}

bool AsyncAssets::worker_step() { return worker_step(0); }

bool AsyncAssets::worker_step(uint8_t minimum_priority) {
    if (!count_) return false;
    unsigned slot = count_;
    uint32_t offset = 0;
    unsigned selected[16],keys[16],used=0,span=1;
    {
        Guard guard(lock_);
        for (unsigned i = 0; i < count_; ++i) {
            const Block& b = blocks_[i];
            if (b.state != State::queued || b.priority < minimum_priority) continue;
            if (slot == count_ || b.priority > blocks_[slot].priority ||
                (b.priority == blocks_[slot].priority && int32_t(b.age - blocks_[slot].age) < 0))
                slot = i;
        }
        if (slot == count_) return false;
        unsigned wanted=blocks_[slot].key;
        unsigned first=wanted;bool ahead=blocks_[slot].priority>=254;
        const unsigned limit=read_ahead_,queued_limit=limit>queued_burst?limit:queued_burst;
        offset=first*block_bytes;
        // Reserve the requested destination first. Ready/pinned bytes are never
        // modified while consumers may hold a view, including during this read.
        blocks_[slot].state=State::reading;selected[used]=slot;keys[used++]=wanted;
        for(unsigned key=first+1;key<first+queued_limit&&uint64_t(key)*block_bytes<size_;++key) {
            unsigned candidate=count_;bool exists=false;
            for(unsigned i=0;i<count_;++i) {
                auto& b=blocks_[i];
                if(b.state!=State::empty&&b.key==key) {
                    exists=true;if(b.state==State::queued)candidate=i;break;
                }
            }
            // Stop before cached or in-flight bytes. A forward burst never
            // rereads a ready block, nor fetches discarded bytes before demand.
            if(exists&&candidate==count_)break;
            if(!exists&&(!ahead||key>=first+limit))break;
            if(!exists)for(unsigned i=0;i<count_;++i) {
                const auto& b=blocks_[i];if(b.pins||b.state==State::reading||b.state==State::queued)continue;
                if(candidate==count_||b.state==State::empty||(blocks_[candidate].state!=State::empty&&int32_t(b.age-blocks_[candidate].age)<0))candidate=i;
            }
            if(candidate==count_)break;
            auto& b=blocks_[candidate];if(!exists)b={key,++clock_,0,0,State::queued};
            b.state=State::reading;selected[used]=candidate;keys[used++]=key;
            ++span;
        }
    }
    unsigned bytes = size_ - offset;
    if (bytes > span*block_bytes) bytes=span*block_bytes;
    bool ok=reader_.read_at(reader_.context,offset,burst_,bytes);
    if(ok&&bytes<span*block_bytes)std::memset(burst_+bytes,0,span*block_bytes-bytes);
    if(ok)for(unsigned i=0;i<used;++i)std::memcpy(storage_+selected[i]*block_bytes,burst_+(keys[i]-offset/block_bytes)*block_bytes,block_bytes);
    {
        Guard guard(lock_);
        // Mutex unlock publishes the completed bytes; view never exposes reading.
        for(unsigned i=0;i<used;++i)blocks_[selected[i]].state=ok?State::ready:State::failed;
    }
    return true;
}
} // namespace mslug
