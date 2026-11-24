// SPDX-License-Identifier: MIT
#pragma once
#include "object_assets.h"

namespace mslug {

// The catalog is immutable after startup. Only the index lives in ESP memory;
// the bitmap data is addressed as regular DAT banks for DMA to RAM_G.
class ZoomColumnCatalog {
public:
    struct Entry {
        uint32_t key[4];
        uint32_t offset;
        uint16_t bytes;
        uint16_t flags;
    };
    static_assert(sizeof(Entry) == 24, "ZCOL directory row");
    static constexpr unsigned opaque = 1;
    static constexpr unsigned transparent = 2;

    ZoomColumnCatalog() = default;
    ~ZoomColumnCatalog();
    ZoomColumnCatalog(const ZoomColumnCatalog&) = delete;
    ZoomColumnCatalog& operator=(const ZoomColumnCatalog&) = delete;

    bool start(AssetReader reader, VideoIo io, uint32_t file, unsigned bytes);
    const Entry* find(const uint32_t key[4]) const;
    bool first_bank(uint32_t& file)const{
        if(!count_||data_at_>=length_)return false;
        file=base_+data_at_;
        return true;
    }
    bool bank_file(uint32_t section_offset, uint32_t& file) const;
    bool range(const Entry&, ObjectAssets::Range&) const;
    const uint8_t* opacity(uint32_t payload,unsigned stride,unsigned rows) const;
    unsigned opacity_count()const{return opacity_count_;}
    unsigned opacity_bytes()const{return opacity_bytes_;}
    const char* error() const { return error_; }

private:
    static constexpr unsigned chunk = 256, blocks = 32;
    static constexpr unsigned bank_bytes = 32768, max_entry_bytes = 8192;
    Entry* entries_[blocks]{};
    uint16_t key_ranges_[257]{};
    VideoIo io_{};
    uint32_t base_ = 0, data_at_ = 0, length_ = 0;
    unsigned count_ = 0;
    uint8_t* opacity_ = nullptr;
    unsigned opacity_count_ = 0, opacity_bytes_ = 0;
    const char* error_ = "ZCOL NOT OPEN";

    const Entry& entry(unsigned i) const { return entries_[i / chunk][i % chunk]; }
    void load_opacity(AssetReader reader);
    void close();
    bool fail(const char* error);
};

}  // namespace mslug
