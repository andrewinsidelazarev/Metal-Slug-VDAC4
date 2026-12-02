// SPDX-License-Identifier: MIT
#include "zoom_catalog.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "ZCOL test line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

namespace {

constexpr unsigned bank = 32768, file = 3 * bank, row_bytes = 24;
constexpr unsigned count = 257;

struct Fixture {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(2 * bank);
    unsigned reads = 0, allocations = 0, live = 0;
    unsigned fail_allocation = 0, fail_read = 0;

    Fixture() {
        std::memcpy(bytes.data(), "MSZCOL01", 8);
        put(8, count);
        put(12, bank);
        put(16, unsigned(bytes.size()));
        put(20, bank);
        for (unsigned i = 0; i < count; ++i) {
            put(row(i), i + 1);
            put(row(i) + 4, 7);
            put(row(i) + 8, 9);
            put(row(i) + 12, 3);
            put(row(i) + 16, bank + 512);
            put(row(i) + 20, 256, 2);
        }
        put(row(1) + 22, mslug::ZoomColumnCatalog::opaque, 2);
        put(row(256) + 16, 0);
        put(row(256) + 22, mslug::ZoomColumnCatalog::transparent, 2);
    }

    static unsigned row(unsigned i) { return 32 + i * row_bytes; }

    void move_index_to_tail() {
        bytes.resize(3 * bank);
        std::memcpy(bytes.data() + 2 * bank, bytes.data() + 32, count * row_bytes);
        std::memset(bytes.data() + 32, 0, count * row_bytes);
        std::memcpy(bytes.data(), "MSZCOL02", 8);
        put(16, unsigned(bytes.size()));
        put(24, 2 * bank);
    }

    void put(unsigned at, uint32_t value, unsigned length = 4) {
        for (unsigned n = 0; n < length; ++n) bytes[at + n] = uint8_t(value >> (8 * n));
    }

    static bool read(void* p, uint32_t at, uint8_t* data, unsigned n) {
        auto& test = *static_cast<Fixture*>(p);
        if (++test.reads == test.fail_read) return false;
        // The bitmap bank must never be read during startup or lookup.
        CHECK(at >= file && at-file <= test.bytes.size() && n <= test.bytes.size()-(at-file));
        CHECK((at-file < bank && n <= bank-(at-file)) || at-file >= 2*bank);
        std::memcpy(data, test.bytes.data() + at - file, n);
        return true;
    }

    static void* allocate(void* p, unsigned n) {
        auto& test = *static_cast<Fixture*>(p);
        if (++test.allocations == test.fail_allocation) return nullptr;
        CHECK(n <= 256 * row_bytes);
        void* memory = std::malloc(n);
        CHECK(memory);
        ++test.live;
        return memory;
    }

    static void deallocate(void* p, void* memory) {
        auto& test = *static_cast<Fixture*>(p);
        CHECK(test.live);
        --test.live;
        std::free(memory);
    }

    bool open(mslug::ZoomColumnCatalog& catalog) {
        mslug::VideoIo io{};
        io.context = this;
        io.allocate = allocate;
        io.deallocate = deallocate;
        return catalog.start({this, read}, io, file, unsigned(bytes.size()));
    }
};

void bad_row(unsigned at, uint32_t value, unsigned size = 4) {
    Fixture fixture;
    fixture.put(at, value, size);
    mslug::ZoomColumnCatalog catalog;
    CHECK(!fixture.open(catalog));
    const uint32_t key[4] = {1, 7, 9, 3};
    CHECK(*catalog.error() && !catalog.find(key) && fixture.live == 0);
}

}  // namespace

int main() {
    {
        Fixture tail;
        tail.move_index_to_tail();
        mslug::ZoomColumnCatalog catalog;
        const uint32_t key[4] = {2, 7, 9, 3};
        CHECK(tail.open(catalog) && catalog.find(key)->offset() == bank+512);
    }
    for (auto at : {bank, 2 * bank + 4, 3 * bank, 0xffff8000u}) {
        Fixture broken;
        broken.move_index_to_tail();
        broken.put(24, at);
        mslug::ZoomColumnCatalog catalog;
        CHECK(!broken.open(catalog) && !broken.live);
    }
    {
        Fixture overlap;
        overlap.move_index_to_tail();
        overlap.put(2*bank + 16, 2*bank);
        mslug::ZoomColumnCatalog catalog;
        CHECK(!overlap.open(catalog) && !overlap.live);
    }
    Fixture fixture;
    {
        mslug::ZoomColumnCatalog catalog;
        const uint32_t first[4] = {1, 7, 9, 3}, second[4] = {2, 7, 9, 3};
        const uint32_t last[4] = {257, 7, 9, 3}, absent[4] = {258, 7, 9, 3};
        CHECK(!catalog.find(first) && fixture.reads == 0);
        CHECK(fixture.open(catalog) && fixture.live == 2 && fixture.reads == 3);
        CHECK(!catalog.find(absent));
        const auto* a = catalog.find(first);
        const auto* b = catalog.find(second);
        const auto* c = catalog.find(last);
        CHECK(a && b && c && !a->flags() && b->flags() == 1 && c->flags() == 2);
        CHECK(a->offset == b->offset && a->bytes == 256 && b->bytes == 256);
        mslug::ObjectAssets::Range range{};
        CHECK(catalog.range(*a, range));
        CHECK(range.file == file + bank && range.bytes == bank && range.offset == 512);
        CHECK(!catalog.range(*c, range) && fixture.reads == 3);
    }
    CHECK(fixture.live == 0);

    bad_row(8, 8193);
    bad_row(12, bank / 2);
    bad_row(16, 3 * bank);
    bad_row(24, 1);
    bad_row(Fixture::row(256), 256);  // Duplicate key across index chunks.
    bad_row(Fixture::row(0) + 16, bank / 2);
    bad_row(Fixture::row(0) + 16, bank + 1);
    bad_row(Fixture::row(0) + 16, 2 * bank);
    bad_row(Fixture::row(0) + 20, 17, 2);
    bad_row(Fixture::row(0) + 20, 8208, 2);
    bad_row(Fixture::row(0) + 22, 3, 2);
    bad_row(Fixture::row(256) + 16, bank);
    {
        Fixture crossing;
        crossing.put(Fixture::row(0) + 16, 2 * bank - 512);
        crossing.put(Fixture::row(0) + 20, 528, 2);
        mslug::ZoomColumnCatalog catalog;
        CHECK(!crossing.open(catalog) && crossing.live == 0);
    }
    for (bool allocation : {false, true}) {
        Fixture partial;
        partial.fail_allocation = allocation ? 2 : 0;
        partial.fail_read = allocation ? 0 : 3;
        mslug::ZoomColumnCatalog catalog;
        CHECK(!partial.open(catalog) && partial.live == 0);
        CHECK(partial.open(catalog) && partial.live == 2);
    }
    std::puts("ZCOL catalog verifies resident lookup, DMA banks, bounds and partial startup cleanup");
}
