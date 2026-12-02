// SPDX-License-Identifier: MIT
#pragma once
#include "object_assets.h"

namespace mslug {

// The catalog is immutable after startup. Only the index lives in ESP memory;
// the bitmap data is addressed as regular DAT banks for DMA to RAM_G.
class ZoomColumnCatalog {
public:
    // В памяти — первые 64 бита ключа MD5 (k28) и одно слово: смещение/512 (биты 0-19), байты/16 (20-29),
    // флаги (30-31). Смещения в секции кратны сектору, размеры кратны 16 и не больше 8192 (k30): 12 байт на
    // столбец, 10 000 столбцов занимают в PSRAM меньше, чем прежние 8192 по 16 байт.
    // В DAT строка по-прежнему 24 байта (полный ключ); совпадение двух ключей по 64 битам строка формата
    // не пропускает (ключи строго возрастают).
    struct Entry {
        uint32_t key[2];
        uint32_t packed;
        uint32_t offset() const { return (packed & 0xfffffu) * 512u; }
        unsigned bytes() const { return (packed >> 20 & 1023u) * 16u; }
        unsigned flags() const { return packed >> 30; }
    };
    static_assert(sizeof(Entry) == 12, "ZCOL index entry in memory");
    static constexpr unsigned row_bytes = 24;   // строка индекса в DAT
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
    static constexpr unsigned chunk = 256, blocks = 48;   // до 12288 столбцов; память — по числу строк в DAT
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
