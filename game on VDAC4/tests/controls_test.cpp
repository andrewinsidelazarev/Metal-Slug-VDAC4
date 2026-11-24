// SPDX-License-Identifier: MIT
#include "controls.h"
#include <cstdio>
#include <cstdlib>
using namespace mslug;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
int main() {
    Input input;
    const uint8_t qaop[] = {0, 0x15, 0x1c, 0x44, 0x4d};
    CHECK(input.packet(qaop, sizeof qaop, 10)); CHECK(input.sample(true, 10).player == 15);
    const uint8_t clear[] = {0, 0xff}; input.packet(clear, sizeof clear, 20); input.sample(true, 20);
    const uint8_t tap[] = {0, 0x29, 0xf0, 0x29};
    input.packet(tap, sizeof tap, 30); auto frame = input.sample(false, 30);
    CHECK(frame.player == 16 && frame.start_pressed); CHECK(!input.sample(false, 30).start_pressed);
    const uint8_t prefix[] = {0, 0xe0}; input.packet(prefix, sizeof prefix, 40);
    const uint8_t ralt[] = {0, 0x11}; input.packet(ralt, sizeof ralt, 41);
    CHECK(input.sample(true, 41).player == 32);
    const uint8_t release[] = {0, 0xe0, 0xf0, 0x11, 0x11};
    input.packet(release, sizeof release, 42); CHECK(input.sample(true, 42).player == 0); // left Alt ignored
    const uint8_t shift[] = {0, 0x12, 0x59}; input.packet(shift, sizeof shift, 49);
    CHECK(input.sample(true, 49).player == 0);
    const uint8_t grenade[] = {0, 0x3a}; input.packet(grenade, sizeof grenade, 50);
    CHECK(input.sample(true, 50).player == 64);
    CHECK(input.sample(true, 551).player == 0);
    const uint8_t joy[] = {0x7f}; input.packet(joy, sizeof joy, 600);
    frame = input.sample(false, 600); CHECK(frame.player == 0x7f && frame.start_pressed);
    const uint8_t emptyjoy[] = {0}; input.packet(emptyjoy, sizeof emptyjoy, 610); input.sample(true, 610);
    const uint8_t f12[] = {0, 7, 0xf0, 7}; input.packet(f12, sizeof f12, 620);
    CHECK(input.sample(true, 620).exit_pressed); CHECK(!input.sample(true, 620).exit_pressed);
    CHECK(!input.packet(nullptr, 0, 621));
    std::puts("controls: R-Type keys, joystick, no mouse, short taps, split prefixes, timeout and F12 passed");
}
