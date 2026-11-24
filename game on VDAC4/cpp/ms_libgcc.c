/* Помощники libgcc для ELF-модулей VDAC4: модуль собирается без библиотек
 * (-nostdlib), а libgcc.a не позиционно-независима (ld падает на ней).
 * Здесь только то, что просит компилятор для кода игры и cpp/ms_rt.cpp.
 * Собирается с -fno-expensive-optimizations, чтобы GCC не узнал в
 * __bswapsi2 перестановку байт и не позвал её сам из себя. */
#include <stdint.h>

typedef unsigned long long u64;
typedef long long s64;

uint32_t __bswapsi2(uint32_t x) {
    return x >> 24 | (x >> 8 & 0xFF00u) | (x << 8 & 0xFF0000u) | x << 24;
}

u64 __ashldi3(u64 a, int b) {
    uint32_t lo = (uint32_t)a, hi = (uint32_t)(a >> 32);
    if (b == 0) return a;
    if (b >= 32) { hi = lo << (b - 32); lo = 0; }
    else { hi = hi << b | lo >> (32 - b); lo <<= b; }
    return (u64)hi << 32 | lo;
}

u64 __lshrdi3(u64 a, int b) {
    uint32_t lo = (uint32_t)a, hi = (uint32_t)(a >> 32);
    if (b == 0) return a;
    if (b >= 32) { lo = hi >> (b - 32); hi = 0; }
    else { lo = lo >> b | hi << (32 - b); hi >>= b; }
    return (u64)hi << 32 | lo;
}

s64 __ashrdi3(s64 a, int b) {
    uint32_t lo = (uint32_t)a; int32_t hi = (int32_t)((u64)a >> 32);
    if (b == 0) return a;
    if (b >= 32) { lo = (uint32_t)(hi >> (b - 32)); hi >>= 31; }
    else { lo = lo >> b | (uint32_t)hi << (32 - b); hi >>= b; }
    return (s64)((u64)(uint32_t)hi << 32 | lo);
}
