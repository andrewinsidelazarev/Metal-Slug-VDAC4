// SPDX-License-Identifier: MIT
#pragma once
namespace mslug::canvas {
constexpr int width=640, height=480;
constexpr int edge(int n,int source,int dest) { return (2*n*dest+source-1)/(2*source); }
constexpr int x(int native) { return edge(native-8,304,width); }
constexpr int y(int native) { return edge(native,224,height); }
static_assert(x(8)==0 && x(312)==width && y(0)==0 && y(224)==height);
}
