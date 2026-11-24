// SPDX-License-Identifier: MIT
#pragma once
#include "ms_rt.h"

namespace ms {
// Jump table for the forward, two-word sprite-column writer in P1.
// Other directions and non-LSPC destinations retain their translated handlers.
template<class Read, class Write>
bool native_sprite_column(Regs* r, uint32_t pc, Read read, Write write) {
    const unsigned offset = pc - 0x05b580u;
    if (offset > 0x74 || (offset & 3) || r->a4 != 0x3c0000) return false;
    const unsigned owner = r->graphics_group ? r->graphics_group : r->a2;
    const unsigned last = 0x05b732;
    unsigned writer = last - (offset / 4) * 10;
    unsigned data = r->d7, attribute = r->d5, source = r->a6;
    for (;;) {
        data = (data & 0xffff0000u) | read(source);
        source += 2;
        write(data, writer, owner);
        data += r->d4;
        write(attribute, writer, owner);
        if (writer == last) break;
        attribute += r->d4;
        writer += 10;
    }
    unsigned control = ((0x8401u + r->d0) << 16) | read(r->a3 + 10);
    write(control, last, owner);
    const unsigned step = 0x02000000u;
    control -= step;
    r->X = control < step;
    control = ((control-step) & 0xffff0000u) | read(r->a3 + 6);
    write(control, last, owner);
    r->d5 = step; r->d6 = control; r->d7 = data; r->a6 = source;
    r->N = control >> 31; r->Z = control == 0; r->V = r->C = 0;
    return true;
}
}
