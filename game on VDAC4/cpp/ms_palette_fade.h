// SPDX-License-Identifier: MIT
#pragma once
#include "ms_rt.h"

namespace ms {
// The P1 shade table has 32 rows of 32 values. For the standard component
// range its entry is exactly floor(component * fade / 31).
inline bool native_palette_fade(Regs* r) {
    const unsigned red = r->d2 & 255, green = r->d3 & 255, blue = r->d4 & 255;
    const unsigned fr = r->M[0xa2ca], fg = r->M[0xa2cb], fb = r->M[0xa2cc];
    const unsigned sp = r->a7 & 65535;
    if ((red | green | blue | fr | fg | fb) > 31 ||
        (r->a7 & 0xf00000) != 0x100000 || (sp & 1) || sp < 20 ||
        (sp > 0xa2ca && sp - 20 <= 0xa2cc)) return false;

    // The original MOVEM leaves its five saved words of 32 bits in work RAM.
    // Keep that observable state even though the native calculation uses locals.
    const uint32_t saved[] = {r->d5, r->d6, r->a0, r->a1, r->d0};
    uint8_t* stack = r->M + sp - 20;
    for (uint32_t value : saved) {
        *stack++ = uint8_t(value >> 24); *stack++ = uint8_t(value >> 16);
        *stack++ = uint8_t(value >> 8);  *stack++ = uint8_t(value);
    }
    const unsigned rr = red - red * fr / 31;
    const unsigned gg = green - green * fg / 31;
    const unsigned bb = blue - blue * fb / 31;
    r->d2 = (r->d2 & 0xffffff00u) | rr;
    r->d3 = (r->d3 & 0xffffff00u) | gg;
    r->d4 = (r->d4 & 0xffff0000u) | (rr << 10) | (gg << 5) | bb;
    r->X = r->V = r->C = 0;
    r->N = r->d0 >> 31; r->Z = r->d0 == 0;
    return true;
}
}
