// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
namespace mslug {
struct Controls {
    uint8_t player; // Neo Geo: up, down, left, right, fire, jump, grenade, D
    bool start_pressed, pause_pressed, exit_pressed;
};
class Input {
public:
    // Wire format: Kempston joystick byte, then raw PS/2 set-2 bytes.
    // No mouse registers, counters or buttons are present in this protocol.
    bool packet(const uint8_t* bytes, size_t count, uint32_t now_ms);
    Controls sample(bool playing, uint32_t now_ms);
    bool wants_exit() const { return ((levels() | pressed_) & 512) != 0; }
private:
    uint16_t levels() const;
    bool key(unsigned code) const { return keys_[code] || keys_[256 + code]; }
    uint8_t keys_[512] = {}, joy_ = 0;
    uint16_t pressed_ = 0;
    uint32_t last_packet_ = 0;
    unsigned pause_bytes_ = 0;
    bool extended_ = false, releasing_ = false, received_ = false;
};
}
