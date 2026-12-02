// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>

namespace mslug {
struct PackedBank {
    uint32_t packed;
    unsigned stored, stream;
    unsigned bytes = 32768;   // RAM_G bytes the stream inflates to
};

// One four-byte entry per possible 32 KiB source bank. The two ranges
// cover native objects/fonts and zoom columns. The file gap between them
// (audio, hot sectors and PROM) consumes no index entries.
// MSZIP003/MSZIP004 also have split banks: four 8 KiB (two 16 KiB) streams instead of one 32 KiB stream.
// Their row is (split number, 0xFFFF); the split rows follow the bank rows.
// A load writes only 8 KiB into RAM_G (BL616 writes INFLATE output over SPI).
class PackedBankIndex {
public:
    struct Range { uint32_t base, bytes; };
    bool load(const uint8_t* descriptor, uint32_t raw_end, uint32_t file_size,
              Range objects, Range columns, bool (*read)(uint32_t,void*,unsigned),
              uint32_t (*crc)(const uint8_t*,unsigned),unsigned reserved_pages=0) {
        count_ = 0;
        constexpr unsigned page = 16384;
        const bool split16 = !std::memcmp(descriptor, "MSZIP004", 8);
        const bool split_format = split16 || !std::memcmp(descriptor, "MSZIP003", 8);
        sub_bytes_ = split16 ? 16384 : 8192;
        sub_count_ = 32768 / sub_bytes_;
        const unsigned splits = split_format ? word(descriptor + 28) >> 16 : 0;
        const unsigned expected = word(descriptor + 28) & (split_format ? 0xffffu : 0xffffffffu);
        if (raw_end > UINT32_MAX - (page - 1) || file_size % page) return false;
        const uint32_t index_at = (raw_end + page - 1) & ~(page - 1);
        if (index_at >= file_size || file_size - index_at <= page) return false;
        payload_ = index_at + page;
        if(reserved_pages>(file_size-payload_)/page)return false;

        unsigned rows = 0;
        const Range sections[] = {objects, columns};
        for (unsigned i = 0; i < 2; ++i) {
            const uint32_t start = word(descriptor + 12 + 8*i);
            const unsigned banks = word(descriptor + 16 + 8*i);
            const Range section = sections[i];
            if (!banks || banks > capacity - rows || (start & 32767) || start < section.base ||
                start - section.base > section.bytes || banks * 32768u > section.bytes - (start - section.base))
                return false;
            groups_[i] = {start, banks, rows};
            rows += banks;
        }
        if (rows > max_rows || splits * sub_count_ > capacity - rows) return false;
        rows_ = rows;
        const unsigned bytes = (rows + splits * sub_count_) * sizeof(Entry);
        if (bytes > page || !read(index_at, entries_, bytes) ||
            crc(reinterpret_cast<const uint8_t*>(entries_), bytes) != word(descriptor + 8)) return false;
        uint32_t occupied_end = payload_;
        unsigned found = 0, split_rows = 0;
        std::memset(split_bits_, 0, sizeof split_bits_);
        for (unsigned i = 0; i < rows + splits * sub_count_; ++i) {
            const auto entry = entries_[i];
            if (i < rows && entry.stream == split_mark) {
                if (entry.sector != split_rows || split_rows >= splits) return false;
                ++split_rows;
                split_bits_[i / 8] |= uint8_t(1u << (i & 7));
                continue;
            }
            if (!entry.stream) {
                if (entry.sector) return false;
                continue;
            }
            const unsigned offset = unsigned(entry.sector) * 512;
            const unsigned stored = sector_bytes(entry.stream);
            if ((entry.stream & 3) || offset<reserved_pages*page || stored > page - (offset & (page - 1)) ||
                offset >= file_size - payload_ || stored > file_size - payload_ - offset) return false;
            const uint32_t end = payload_ + offset + stored;
            if (end > occupied_end) occupied_end = end;
            ++found;
        }
        if (!found || found != expected || split_rows != splits || file_size - occupied_end >= page) return false;
        count_ = found;
        return true;
    }
    unsigned count() const { return count_; }
    bool find(uint32_t file, PackedBank& result) const {
        if (!count_ || (file & 8191)) return false;
        for (const auto& group : groups_) {
            if (file < group.first) continue;
            const unsigned index = (file - group.first) >> 15;
            if (index >= group.banks) continue;
            auto entry = entries_[group.row + index];
            unsigned bytes = 32768;
            if (entry.stream == split_mark) {
                if (file & (sub_bytes_ - 1)) return false;
                entry = entries_[rows_ + entry.sector * sub_count_ + (file & 32767) / sub_bytes_];
                bytes = sub_bytes_;
            } else if (file & 32767) return false;
            if (!entry.stream) return false;
            result = {payload_ + unsigned(entry.sector) * 512, sector_bytes(entry.stream), entry.stream, bytes};
            return true;
        }
        return false;
    }
    // RAM_G bank that holds a native object at this file offset: 8 KiB in split banks, else 32 KiB.
    unsigned bank_bytes(uint32_t file) const {
        const auto& group = groups_[0];
        if (!count_ || file < group.first) return 32768;
        const unsigned index = (file - group.first) >> 15;
        if (index >= group.banks) return 32768;
        const unsigned row = group.row + index;
        return (split_bits_[row / 8] >> (row & 7)) & 1 ? sub_bytes_ : 32768;
    }
private:
    struct Entry { uint16_t sector, stream; };
    static_assert(sizeof(Entry) == 4, "Packed DAT directory entry");
    struct Group { uint32_t first; unsigned banks, row; };
    // The directory is one 16 KiB page: 4096 entries, bank rows first, then the split rows (k30: was 3584
    // entries and 2048 rows; the ZCOL banks of the ending outgrew them).
    static constexpr unsigned capacity = 4096, max_rows = 3072, split_mark = 0xffff;
    unsigned sub_bytes_, sub_count_;
    alignas(4) Entry entries_[capacity];
    uint8_t split_bits_[max_rows / 8];
    Group groups_[2];
    uint32_t payload_;
    unsigned count_, rows_;
    static unsigned sector_bytes(unsigned n) { return (n + 511) & ~511u; }
    static uint32_t word(const uint8_t* p) {
        return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
};
}
