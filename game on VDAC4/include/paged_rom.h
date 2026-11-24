// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"
#include <atomic>
namespace mslug {
// A single logic/audio worker owns each instance. ROM is immutable; unlike
// textures it needs no display generations. The reader runs on the worker.
class PagedRom {
public:
    static constexpr unsigned page_bytes = 16384, max_pages = 4096, max_slots = 512;
    bool start(uint8_t* storage, unsigned slots, uint32_t offset, uint32_t bytes, AssetReader reader,unsigned page_shift=14);
    uint8_t read8(uint32_t address);
    uint16_t read16(uint32_t address);
    // 8 байтов с address (кратен 8), если они уже в памяти (закреплённая строка или страница),
    // иначе nullptr; ничего не читает. Указатель живёт до вытеснения страницы (on_evict).
    const uint8_t* line8(uint32_t address);
    void on_evict(void (*hook)()) { on_evict_ = hook; }
    // Страница с указателем из line8 использована (чтения мимо read8/read16 — для очереди вытеснения).
    void touch(const uint8_t* line) {
        const uintptr_t at = uintptr_t(line - storage_);
        if (storage_ && at < (uintptr_t(slots_) << page_shift_)) used_[at >> page_shift_] = ++clock_;
    }
    bool pin_lines(const uint8_t* data,unsigned bytes);
    bool failed() const { return failed_; }
    uint32_t misses() const { return misses_.load(std::memory_order_relaxed); }
    uint32_t reads() const { return reads_; }
    // Промах читает одним запросом выровненную группу из pages страниц;
    // в кэш попадают страницы группы, которых там ещё нет.
    void fetch_pages(unsigned pages) { fetch_ = pages >= 1 && pages <= 16 ? pages : 1; }
private:
    uint8_t* storage_ = nullptr;
    unsigned slots_ = 0, page_shift_=14, page_size_=page_bytes;
    uint32_t offset_ = 0, bytes_ = 0;
    std::atomic<uint32_t> misses_{0};
    int16_t directory_[max_pages] = {};
    int16_t pages_[max_slots] = {};
    uint32_t used_[max_slots] = {}, clock_ = 0;
    AssetReader reader_{};
    unsigned fetch_ = 1;
    uint32_t reads_ = 0;
    uint8_t* group_ = nullptr; // буфер группы (fetch_ страниц), выделяет владелец
public:
    void group_buffer(uint8_t* buffer) { group_ = buffer; }
private:
    int victim();
    void drop(int slot);
    void (*on_evict_)() = nullptr;
    const uint8_t* pinned_line(uint32_t address);
    const uint8_t* find_pinned_line(uint32_t address) const;
    struct Line { uint32_t tag; const uint8_t* data; };
    Line recent_[64]{};
    const uint8_t* pinned_=nullptr;
    bool failed_ = false;
};
}
