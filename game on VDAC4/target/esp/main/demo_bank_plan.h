// SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

struct DemoBankPlan {
    static constexpr unsigned header_offset = 832;
    static constexpr unsigned bank_bytes = 32768;
    static constexpr unsigned limit = 3;
    static constexpr unsigned max_lead_ticks = 60;
    struct Bank {
        uint32_t section_offset;
        unsigned lead_ticks;
    };

    Bank banks[limit]{};
    unsigned count = 0;
    unsigned threshold = 0;
    unsigned mode = 0;

    bool read(const uint8_t (&header)[2048], uint32_t section_bytes) {
        count = 0;
        const uint8_t* table = header + header_offset;
        if (std::memcmp(table, "MSDEMO01", 8)) return true;
        const unsigned size = word(table + 8);
        threshold = word(table + 12);
        mode = word(table + 16);
        if (!size || size > limit || !threshold || threshold > 0x7fff || mode != 1 ||
            section_bytes < bank_bytes) return false;

        unsigned previous_lead = 0;
        for (unsigned i = 0; i < size; ++i) {
            const auto* row = table + 20 + i * 8;
            const uint32_t offset = word(row);
            const unsigned lead = word(row + 4);
            if (!offset || offset % bank_bytes || offset > section_bytes - bank_bytes ||
                !lead || lead < previous_lead || lead > max_lead_ticks) return false;
            for (unsigned j = 0; j < i; ++j)
                if (banks[j].section_offset == offset) return false;
            banks[i] = {offset, lead};
            previous_lead = lead;
        }
        count = size;
        return true;
    }

private:
    static uint32_t word(const uint8_t* p) {
        return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }
};

// Consumed on the logic task. A reset in scroll at the scene transition does
// not cancel the cue. Leaving the BIOS demo mode cancels its remaining window.
class DemoBankTrigger {
public:
    uint32_t observe(const DemoBankPlan& plan, const uint8_t* wram, uint32_t tick) {
        constexpr unsigned bios_user_mode = 0xfdaf;
        constexpr unsigned scroll_x_integer = 0x6f50;
        if (!plan.count || wram[bios_user_mode] != plan.mode) {
            below_ = false;
            return started_ = 0;
        }
        const unsigned scroll = unsigned(wram[scroll_x_integer]) << 8 | wram[scroll_x_integer + 1];
        if (started_ && tick - started_ >= plan.banks[plan.count - 1].lead_ticks) started_ = 0;
        const bool below = scroll < plan.threshold;
        if (below_ && !below && scroll <= 0x7fff) started_ = tick;
        below_ = below;
        return started_;
    }

private:
    uint32_t started_ = 0;
    bool below_ = false;
};

// Consumed on the renderer. Expired hints leave the normal demand path in
// charge. A rejected hint can be tried again while its deadline is ahead.
class DemoBankQueue {
public:
    unsigned next(const DemoBankPlan& plan, uint32_t cue, uint32_t tick) {
        if (!cue) return plan.count;
        if (cue != cue_) { cue_ = cue; next_ = 0; }
        while (next_ < plan.count && tick - cue >= plan.banks[next_].lead_ticks) ++next_;
        return next_;
    }
    void accepted() { ++next_; }

private:
    uint32_t cue_ = 0;
    unsigned next_ = 0;
};

extern DemoBankPlan ms_demo_bank_plan;
extern std::atomic<uint32_t> ms_demo_bank_cue;
