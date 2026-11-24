// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>
// Stable 128-bit identity for verified graphics recipes, shared with the offline packer.
namespace mslug {
// Lower bounds of the 256 possible high bytes in a sorted graphics index.
// Both on-disk catalogs validate their full 128-bit order before calling this.
template<class KeyAt>
void build_key_ranges(uint16_t (&ranges)[257],unsigned count,KeyAt key_at){
    unsigned index=0;
    for(unsigned prefix=0;prefix<256;++prefix){
        ranges[prefix]=uint16_t(index);
        while(index<count&&(key_at(index)>>24)==prefix)++index;
    }
    ranges[256]=uint16_t(count);
}
class ObjectKey {
public:
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    uint8_t buf[64]; uint64_t len = 0; unsigned fill = 0;
    static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
    void block(const uint8_t* p) {
        static const uint32_t K[64] = {
            0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
            0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
            0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
            0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
            0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
            0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
            0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
            0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
        static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                  5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                                  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
        uint32_t w[16];
        for (int i = 0; i < 16; ++i) w[i] = p[i * 4] | p[i * 4 + 1] << 8 | p[i * 4 + 2] << 16 | uint32_t(p[i * 4 + 3]) << 24;
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; ++i) {
            uint32_t f; int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
            else { f = c ^ (b | ~d); g = (7 * i) & 15; }
            uint32_t t = d; d = c; c = b; b = b + rol(a + f + K[i] + w[g], R[i]); a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    void update(const uint8_t* p, size_t n) {
        len += n;
        while (n) {
            unsigned k = unsigned(n < 64 - fill ? n : 64 - fill);
            std::memcpy(buf + fill, p, k); fill += k; p += k; n -= k;
            if (fill == 64) { block(buf); fill = 0; }
        }
    }
    // Дополнение MD5 прямо в буфере (0x80, нули до 56 байт, длина в битах), а не побайтовыми
    // вызовами update: в эмуляторе те вызовы были самой дорогой строкой снимка сцены.
    void finish(uint32_t* out) {
        const uint64_t bits=len*8;
        buf[fill++]=0x80;
        if(fill>56){std::memset(buf+fill,0,64-fill);block(buf);fill=0;}
        std::memset(buf+fill,0,56-fill);
        for(unsigned n=0;n<8;++n)buf[56+n]=uint8_t(bits>>(8*n));
        block(buf);fill=0;
        std::memcpy(out,h,16);
    }
};
}
