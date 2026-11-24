// SPDX-License-Identifier: MIT
#include "demo_bank_plan.h"
#include "scene_bank_plan.h"
#include "object_dma.h"
#include "zoom_catalog.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#define CHECK(value) do { \
    if (!(value)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #value); std::exit(1); } \
} while (false)

namespace {
uint32_t word(const uint8_t* p) {
    return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

struct Device {
    std::ifstream file;
    std::vector<uint8_t> gpu = std::vector<uint8_t>(0x300000);
    std::vector<uint32_t> warmed;
    std::vector<uint32_t> copied;
    bool locked = false;

    static bool read(void* p, uint32_t offset, uint8_t* out, unsigned bytes) {
        auto& device = *static_cast<Device*>(p);
        device.file.seekg(offset);
        return bool(device.file.read(reinterpret_cast<char*>(out), bytes));
    }
    static void* allocate(void*, unsigned bytes) { return std::malloc(bytes); }
    static void release(void*, void* p) { std::free(p); }
    static void lock(void* p) {
        auto& device = *static_cast<Device*>(p);
        CHECK(!device.locked);
        device.locked = true;
    }
    static void unlock(void* p) {
        auto& device = *static_cast<Device*>(p);
        CHECK(device.locked);
        device.locked = false;
    }
    static void wake(void*) {}
    static bool warm(void* p, uint32_t file) {
        auto& device = *static_cast<Device*>(p);
        CHECK(!device.locked && file % 16384 == 0);
        device.warmed.push_back(file);
        return true;
    }
    static bool copy(void* p, uint32_t file, uint32_t ramg, unsigned bytes) {
        auto& device = *static_cast<Device*>(p);
        const auto& warmed = device.warmed;
        CHECK(!device.locked && bytes == DemoBankPlan::bank_bytes);
        CHECK(warmed.size() >= 2 && warmed[warmed.size() - 2] == file && warmed.back() == file + 16384);
        CHECK(ramg <= device.gpu.size() - bytes);
        device.copied.push_back(file);
        return read(p, file, device.gpu.data() + ramg, bytes);
    }
};

uint32_t replay(const DemoBankPlan& plan, const std::filesystem::path& path, unsigned expected_frames) {
    std::ifstream trace(path);
    CHECK(trace);
    DemoBankTrigger trigger;
    std::array<uint8_t, 0x10000> ram{};
    uint32_t event = 0;
    unsigned seen = 0, active = 0;
    for (std::string line; std::getline(trace, line);) {
        if (line.compare(0, 6, "SCENE,") != 0) continue;
        unsigned tick, scroll, fraction, mirror, state, mode;
        CHECK(std::sscanf(line.c_str(), "SCENE,%u,%u,%u,%u,%u,%u", &tick, &scroll,
                          &fraction, &mirror, &state, &mode) == 6);
        CHECK(tick == ++seen);
        ram[0x6f50] = uint8_t(scroll >> 8);
        ram[0x6f51] = uint8_t(scroll);
        ram[0xfdaf] = uint8_t(mode);
        const uint32_t observed = trigger.observe(plan, ram.data(), tick);
        if (observed) {
            if (!event) event = observed;
            CHECK(event == observed);
            ++active;
        }
    }
    CHECK(seen == expected_frames);
    if (event) CHECK(active == plan.banks[plan.count - 1].lead_ticks);
    return event;
}

void service(mslug::ObjectDma& dma) {
    CHECK(dma.step());
    CHECK(dma.step());
    CHECK(dma.step());
    CHECK(!dma.step());
}
}  // namespace

int main(int argc, char** argv) {
    CHECK(argc == 5);
    Device device;
    device.file.open(argv[1], std::ios::binary);
    CHECK(device.file);
    uint8_t header[2048]{};
    CHECK(Device::read(&device, 0, header, sizeof header));
    const uint32_t column_base = word(header + 1040);
    const uint32_t column_bytes = word(header + 1044);
    DemoBankPlan plan;
    CHECK(plan.read(header, column_bytes) && plan.count == 3);
    CHECK(plan.threshold == 1440 && plan.mode == 1);

    uint8_t old_header[2048]{};
    std::ifstream original(argv[2], std::ios::binary);
    CHECK(original.read(reinterpret_cast<char*>(old_header), sizeof old_header));
    DemoBankPlan old_demo;
    CHECK(old_demo.read(old_header, column_bytes) && old_demo.count == 0);
    SceneBankPlan old_scene, new_scene;
    CHECK(old_scene.read(old_header, word(header + 368), word(header + 372)));
    CHECK(new_scene.read(header, word(header + 368), word(header + 372)));
    CHECK(old_scene.count == 3 && new_scene.count == old_scene.count);
    CHECK(std::memcmp(old_scene.files, new_scene.files, sizeof old_scene.files) == 0);
    CHECK(std::memcmp(old_header + 512, header + 512, 320) == 0);
    CHECK(!old_demo.read(header, 0));
    uint8_t bad_header[2048]{};
    std::memcpy(bad_header, header, sizeof bad_header);
    bad_header[DemoBankPlan::header_offset + 20] |= 1;
    CHECK(!old_demo.read(bad_header, column_bytes));
    std::memcpy(bad_header, header, sizeof bad_header);
    std::memcpy(bad_header + DemoBankPlan::header_offset + 28,
                bad_header + DemoBankPlan::header_offset + 20, 4);
    CHECK(!old_demo.read(bad_header, column_bytes));

    mslug::ZoomColumnCatalog catalog;
    mslug::VideoIo video_io{};
    video_io.allocate = Device::allocate;
    video_io.deallocate = Device::release;
    CHECK(catalog.start({&device, Device::read}, video_io, column_base, column_bytes));
    std::array<uint32_t, DemoBankPlan::limit> files{};
    for (unsigned i = 0; i < plan.count; ++i)
        CHECK(catalog.bank_file(plan.banks[i].section_offset, files[i]));
    uint32_t invalid = 0;
    CHECK(!catalog.bank_file(0, invalid) && !catalog.bank_file(column_bytes, invalid));

    constexpr auto bank = DemoBankPlan::bank_bytes;
    const mslug::ObjectDmaIo io{&device, Device::lock, Device::unlock, Device::copy, Device::wake, Device::warm};
    mslug::ObjectDma full;
    CHECK(full.start(io, column_base + column_bytes, 0, bank, bank));
    full.begin_frame();
    uint32_t visible = 0;
    CHECK(full.request(old_scene.files[0], bank, visible) == mslug::ObjectReady::pending);
    service(full);
    full.submitted();
    full.retired();
    full.begin_frame();
    CHECK(!full.prefetch(files[0], bank, true));
    CHECK(full.resident(old_scene.files[0], bank, visible));
    device.copied.clear();
    device.warmed.clear();

    const uint32_t cue = replay(plan, argv[3], 4100);
    CHECK(cue == 3286 && replay(plan, argv[4], 6500) == 0);
    DemoBankQueue queue;
    CHECK(queue.next(plan, 0, cue) == plan.count);
    CHECK(queue.next(plan, cue, cue) == 0);
    mslug::ObjectDma dma;
    CHECK(dma.start(io, column_base + column_bytes, 0, bank * 4, bank));
    CHECK(dma.prefetch(files[0], bank, true));
    queue.accepted();
    CHECK(!dma.step(true, false));
    CHECK(device.copied.empty() && device.warmed.empty());
    CHECK(queue.next(plan, cue, cue + 1) == 1 && !dma.prefetch(files[1], bank, true));
    service(dma);
    CHECK(dma.prefetch(files[1], bank, true));
    queue.accepted();
    service(dma);
    CHECK(queue.next(plan, cue, cue + 10) == 2 && dma.prefetch(files[2], bank, true));
    queue.accepted();
    service(dma);
    CHECK(queue.next(plan, cue, cue + 11) == plan.count);
    CHECK(device.copied.size() == 3 && device.warmed.size() == 6);

    dma.begin_frame();
    for (unsigned i = 0; i < plan.count; ++i) {
        uint32_t ramg = 0;
        CHECK(dma.request(files[i], bank, ramg) == mslug::ObjectReady::ready);
        CHECK(device.copied[i] == files[i]);
        std::array<uint8_t, bank> expected{};
        CHECK(Device::read(&device, files[i], expected.data(), bank));
        CHECK(std::memcmp(expected.data(), device.gpu.data() + ramg, bank) == 0);
    }
    unsigned loaded = 0, used = 0;
    dma.prefetch_stats(loaded, used);
    CHECK(loaded == 3 && used == 3);
    DemoBankQueue delayed;
    CHECK(delayed.next(plan, cue, cue + 14) == 2);
    CHECK(delayed.next(plan, cue, cue + 16) == plan.count);
    CHECK(delayed.next(plan, cue + 100, cue + 100) == 0);

    DemoBankTrigger mode_change;
    std::array<uint8_t, 0x10000> ram{};
    ram[0xfdaf] = 1;
    CHECK(mode_change.observe(plan, ram.data(), cue - 1) == 0);
    ram[0x6f50] = uint8_t(plan.threshold >> 8);
    ram[0x6f51] = uint8_t(plan.threshold);
    CHECK(mode_change.observe(plan, ram.data(), cue) == cue);
    ram[0xfdaf] = 2;
    CHECK(mode_change.observe(plan, ram.data(), cue + 1) == 0);
    ram[0xfdaf] = 1;
    CHECK(mode_change.observe(plan, ram.data(), cue + 2) == 0);
    std::printf("Demo cue at tick %u, no game cues, deadlines 14/14/16 ticks\n", cue);
    std::puts("3 catalog banks, 6 warm pages, 3 direct 32 KiB copies, 3 exact demand hits");
    std::puts("Legacy header preserved, invalid hints rejected, audio gate and visible pins preserved");
}
