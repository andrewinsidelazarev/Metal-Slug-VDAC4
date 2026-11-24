// SPDX-License-Identifier: MIT
#pragma once
namespace mslug {
constexpr int floor_ratio(int value,int denominator) {return value>=0?value/denominator:-((-value+denominator-1)/denominator);}
constexpr int round_ratio(int value,int denominator) {return value>=0?(value+denominator/2)/denominator:-((-value+denominator/2)/denominator);}
constexpr int hq_y(int native_y) {return floor_ratio(native_y*15,7);}
constexpr int hq_edge(int logical) {return floor_ratio(logical*16+4,10);}
// Half-pixel vertex shift supplies the same global source sampling phase to
// every bitmap. Rounding to Q4 is less than 1/64 texel, below the 1/16 minimum
// sample margin of the exact 8/5 grid. No per-glyph C/F correction is needed.
constexpr int hq_vertex(int logical) {return round_ratio(logical*128,5)-8;}
// The cartridge masks eight native pixels on either side of its 320-wide
// raster. Keep the 640-wide offline canvas, display its active 608 columns.
// 152/256 is the exact inverse of 1024/608; it costs the GPU the same as 160.
constexpr int hq_edge_x(int logical){return floor_ratio((logical-16)*64+19,38);}
constexpr int hq_vertex_x(int logical){return hq_edge_x(logical)*16;}
// Exact Q8 sampling phase at that integer physical edge. Per-bitmap phase
// avoids Q4 rounding moving a font sample across a texel boundary.
constexpr int hq_phase_x(int logical){return hq_edge_x(logical)*152+76-(logical-16)*256;}
}
