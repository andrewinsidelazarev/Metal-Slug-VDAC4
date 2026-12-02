// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>

namespace mslug {
// Background strips: every part of one background source (a sprite column the game's scroll-plane
// code writes) in part order, as one zlib stream. A strip is inflated into RAM_G once, when it comes
// on screen or just before, and stays while the column is in the scene; a bank load writes 8-32 KiB of
// which a frame uses about a quarter.
// DAT header byte 720: "MSSTRP01", index_at, count, index_crc, payload_end (the file size).
// At index_at: count rows {first part u16, parts u16, raw/512 u16, stream bytes u16, DAT offset u32}
// in ascending first-part order; the streams follow from the next 16 KiB page. A stream is padded to a
// dword, stored in whole 512-byte sectors and never crosses a 16 KiB Evo page.
class StripIndex {
public:
    struct Entry { uint16_t first, parts, pages, stream; uint32_t at; };
    static_assert(sizeof(Entry) == 12, "DAT strip row");
    static constexpr unsigned header_offset = 720, page = 16384;
    using Allocate = void* (*)(unsigned);
    using Free = void (*)(void*);
    // false: a present but invalid table. No table: true with count()==0.
    bool load(const uint8_t* header, uint32_t file_size, bool (*read)(uint32_t, void*, unsigned),
              uint32_t (*crc)(const uint8_t*, unsigned), Allocate allocate, Free release) {
        close(release);
        const uint8_t* d = header + header_offset;
        if (std::memcmp(d, "MSSTRP01", 8)) return true;
        const uint32_t index_at = word(d + 8), count = word(d + 12), sum = word(d + 16), end = word(d + 20);
        if (!count || count > 32768 || (index_at & (page - 1)) || end != file_size || index_at >= end ||
            count * sizeof(Entry) > end - index_at) return false;
        const unsigned bytes = count * sizeof(Entry);
        const uint32_t payload = (index_at + bytes + page - 1) & ~(page - 1);
        auto* rows = static_cast<Entry*>(allocate(bytes));
        auto* order = static_cast<uint16_t*>(allocate(count * 2));
        if (!rows || !order || !read(index_at, rows, bytes) || crc(reinterpret_cast<const uint8_t*>(rows), bytes) != sum) {
            if (rows) release(rows);
            if (order) release(order);
            return false;
        }
        for (unsigned i = 0; i < count; ++i) {
            const auto& e = rows[i];
            const unsigned stored = (e.stream + 511u) & ~511u;
            if ((i && e.first <= rows[i - 1].first) || !e.parts || !e.pages || e.pages > 127 || !e.stream ||
                (e.stream & 3) || (e.at & 511) || e.at < payload || e.at >= end || stored > end - e.at ||
                stored > page - (e.at & (page - 1)) || e.pages * 512u > end - e.at) {
                release(rows); release(order); return false;
            }
            order[i] = uint16_t(i);
        }
        // Streams are laid out in scroll order: a second order finds a row by its DAT offset.
        for (unsigned i = 1; i < count; ++i) {
            const uint16_t v = order[i]; unsigned j = i;
            for (; j && rows[order[j - 1]].at > rows[v].at; --j) order[j] = order[j - 1];
            order[j] = v;
        }
        for (unsigned i = 1; i < count; ++i)
            if (rows[order[i]].at < rows[order[i - 1]].at + ((rows[order[i - 1]].stream + 511u) & ~511u)) {
                release(rows); release(order); return false;
            }
        rows_ = rows; order_ = order; count_ = count; payload_ = payload; end_ = end;
        return true;
    }
    void close(Free release) {
        if (rows_ && release) release(rows_);
        if (order_ && release) release(order_);
        rows_ = nullptr; order_ = nullptr; count_ = 0; payload_ = end_ = 0;
    }
    unsigned count() const { return count_; }
    // The largest RAM_G size of a strip (its inflated stream).
    unsigned max_bytes() const { unsigned m = 0; for (unsigned i = 0; i < count_; ++i) if (rows_[i].pages * 512u > m) m = rows_[i].pages * 512u; return m; }
    unsigned memory_bytes() const { return count_ * (sizeof(Entry) + 2); }
    // The strip of a background source: its first part index and part count must match.
    const Entry* find(unsigned first, unsigned parts) const {
        unsigned lo = 0, hi = count_;
        while (lo < hi) { const unsigned m = (lo + hi) / 2; if (rows_[m].first < first) lo = m + 1; else hi = m; }
        return lo < count_ && rows_[lo].first == first && rows_[lo].parts == parts ? &rows_[lo] : nullptr;
    }
    // The strip whose stream starts at this DAT offset (its RAM_G key).
    const Entry* at(uint32_t file) const {
        if (file < payload_ || file >= end_) return nullptr;
        unsigned lo = 0, hi = count_;
        while (lo < hi) { const unsigned m = (lo + hi) / 2; if (rows_[order_[m]].at < file) lo = m + 1; else hi = m; }
        return lo < count_ && rows_[order_[lo]].at == file ? &rows_[order_[lo]] : nullptr;
    }
    bool contains(uint32_t file) const { return count_ && file >= payload_ && file < end_; }
    uint32_t payload() const { return payload_; }
    uint32_t end() const { return end_; }
private:
    Entry* rows_ = nullptr;
    uint16_t* order_ = nullptr;
    unsigned count_ = 0;
    uint32_t payload_ = 0, end_ = 0;
    static uint32_t word(const uint8_t* p) {
        return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
};
}
