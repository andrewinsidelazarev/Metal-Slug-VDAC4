// SPDX-License-Identifier: MIT
#include "controls.h"
#include <cstring>
namespace mslug {
uint16_t Input::levels() const {
    uint16_t out = 0;
    if ((joy_ & 8) || key(0x75) || key(0x15)) out |= 1; // up / Q
    if ((joy_ & 4) || key(0x72) || key(0x1c)) out |= 2; // down / A
    if ((joy_ & 2) || key(0x6b) || key(0x44)) out |= 4; // left / O
    if ((joy_ & 1) || key(0x74) || key(0x4d)) out |= 8; // right / P
    if ((joy_ & 16) || key(0x1a) || key(0x29) || key(0x5a)) out |= 16; // fire: Z / Space / Enter
    if ((joy_ & 32) || key(0x22) || keys_[0x111]) out |= 32; // jump: X / right Alt
    if ((joy_ & 64) || key(0x21) || key(0x3a)) out |= 64; // grenade: C / M
    if (key(0x76)) out |= 256;
    if (key(0x07)) out |= 512;
    return out;
}
bool Input::packet(const uint8_t* bytes, size_t count, uint32_t now_ms) {
    if (!bytes || !count) return false;
    uint16_t before = levels();
    joy_ = bytes[0]; last_packet_ = now_ms; received_ = true;
    pressed_ |= levels() & ~before;
    for (size_t i = 1; i < count; ++i) {
        uint8_t code = bytes[i];
        if (pause_bytes_) { --pause_bytes_; continue; }
        if (code == 0xe1) { pause_bytes_ = 7; extended_ = releasing_ = false; continue; }
        if (code == 0xe0) { extended_ = true; continue; }
        if (code == 0xf0) { releasing_ = true; continue; }
        before = levels();
        if (code == 0xff) {
            std::memset(keys_, 0, sizeof(keys_)); extended_ = releasing_ = false;
        } else {
            keys_[code + (extended_ ? 256 : 0)] = !releasing_;
            extended_ = releasing_ = false;
        }
        pressed_ |= levels() & ~before;
    }
    return true;
}
Controls Input::sample(bool playing, uint32_t now_ms) {
    // A transport heartbeat is required even when no key changes. On loss,
    // release held controls rather than leaving the soldier walking/firing.
    if (received_ && uint32_t(now_ms - last_packet_) > 500) {
        std::memset(keys_, 0, sizeof(keys_)); joy_ = 0; pressed_ = 0;
        extended_ = releasing_ = false; pause_bytes_ = 0; received_ = false;
    }
    uint16_t buttons = levels() | pressed_;
    Controls result{uint8_t(buttons), !playing && bool(pressed_ & 16),
                    bool(pressed_ & 256), bool(pressed_ & 512)};
    pressed_ = 0;
    return result;
}
}
