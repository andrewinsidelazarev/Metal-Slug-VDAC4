// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"

namespace mslug {
class PackedProm {
public:
    static constexpr unsigned page_bytes=2048, page_count=1024, scratch_bytes=32768;
    enum class Result { ready, no_memory, invalid };
    Result open(AssetReader reader,uint32_t offset,unsigned bytes,uint32_t expected_crc,uint8_t* scratch,
                void* (*allocate)(unsigned),void (*release)(void*));
    void close();
    bool read(uint32_t address,uint8_t* out,unsigned bytes)const;
    unsigned resident_bytes()const{return resident_bytes_;}
private:
    static constexpr unsigned max_slabs=64, max_payload=1024*1024, data_at=scratch_bytes;
    struct Page {uint32_t at;unsigned bytes;};
    Page pages_[page_count]{};
    uint8_t* slabs_[max_slabs]{};
    void (*release_)(void*)=nullptr;
    unsigned resident_bytes_=0;
    unsigned slab_bytes_=0;
};
}
