// Среда переведённого кода, которая есть в каждом модуле: память, стек,
// регистр состояния, арифметика с флагами. Один в один с прелюдией
// build/lift/mslug_code.py. Переходы по адресу — ms_core.cpp (приложение).
#include "ms_rt.h"

namespace ms {

// ---- память ----
// ПЗУ из кэша строк (Regs::rom) — без вызова приложения; иначе плата, которая строку и заполнит.
// Вариант MS_ROM_LINES_CHECK: модуль кэш не смотрит, приложение сверяет его с обычным чтением.
#if defined(MS_MODULE) && !defined(MS_ROM_LINES_CHECK)
static inline const uint8_t* rom_line(Regs* R, uint32_t a) {
    const RomLine& line = R->rom[rom_slot(a)];
    if (line.tag == a >> 3) return line.data;
    return MS_VIA(rom_line)(a);     // строка уже в памяти — приложение кладёт её в кэш; иначе nullptr
}
#else
static inline const uint8_t* rom_line(Regs*, uint32_t) { return nullptr; }
#endif
uint32_t rb(Regs* R, uint32_t a) {
    a &= 0xFFFFFFu;
    if ((a & 0xF00000u) == 0x100000u) return R->M[a & 0xFFFFu];
    if (const uint8_t* p = rom_line(R, a)) return p[a & 7];
    return MS_VIA(r8)(a);
}
uint32_t rw(Regs* R, uint32_t a) {
    a &= 0xFFFFFEu;
    if ((a & 0xF00000u) == 0x100000u) { const uint8_t* m = R->M + (a & 0xFFFFu); return uint32_t(m[0]) << 8 | m[1]; }
    if (const uint8_t* p = rom_line(R, a)) { p += a & 6; return uint32_t(p[0]) << 8 | p[1]; }
    return MS_VIA(r16)(a);
}
uint32_t rl(Regs* R, uint32_t a) {
    a &= 0xFFFFFEu;
    if ((a & 0xF00000u) == 0x100000u && (a & 0xFFFFu) <= 0xFFFCu) {
        const uint8_t* m = R->M + (a & 0xFFFFu);
        return uint32_t(m[0]) << 24 | uint32_t(m[1]) << 16 | uint32_t(m[2]) << 8 | m[3];
    }
    if ((a & 7) <= 4)
        if (const uint8_t* p = rom_line(R, a)) {
            p += a & 6;
            return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
        }
    const uint32_t high = rw(R, a);
    return high << 16 | rw(R, (a + 2) & 0xFFFFFFu);
}
void wb(Regs* R, uint32_t a, uint32_t v) {
    a &= 0xFFFFFFu;
    if ((a & 0xF00000u) == 0x100000u) { R->M[a & 0xFFFFu] = uint8_t(v); return; }
    MS_VIA(w8)(a, v & 0xFFu);
}
void ww(Regs* R, uint32_t a, uint32_t v) {
    a &= 0xFFFFFEu;
    if ((a & 0xF00000u) == 0x100000u) { uint8_t* m = R->M + (a & 0xFFFFu); m[0] = uint8_t(v >> 8); m[1] = uint8_t(v); return; }
    MS_VIA(w16)(a, v & 0xFFFFu);
}
void wl(Regs* R, uint32_t a, uint32_t v) {
    a &= 0xFFFFFEu;
    if ((a & 0xF00000u) == 0x100000u && (a & 0xFFFFu) <= 0xFFFCu) {
        uint8_t* m = R->M + (a & 0xFFFFu);
        m[0] = uint8_t(v >> 24); m[1] = uint8_t(v >> 16); m[2] = uint8_t(v >> 8); m[3] = uint8_t(v);
        return;
    }
    MS_VIA(w16)(a, v >> 16); MS_VIA(w16)((a + 2) & 0xFFFFFFu, v & 0xFFFFu);
}
void push4(Regs* R, uint32_t v) { R->a7 -= 4; wl(R, R->a7, v); }
void push2(Regs* R, uint32_t v) { R->a7 -= 2; ww(R, R->a7, v); }
uint32_t pop4(Regs* R) { uint32_t v = rl(R, R->a7); R->a7 += 4; return v & 0xFFFFFFu; }
uint32_t pop2(Regs* R) { uint32_t v = rw(R, R->a7); R->a7 += 2; return v; }

// ---- регистр состояния ----
void set_sr(Regs* R, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s) {
    uint32_t sup = s >> 13 & 1;
    if (sup != R->S) { uint32_t t = R->a7; R->a7 = R->OSP; R->OSP = t; R->S = sup; }
    R->IPL = s >> 8 & 7;
    set_ccr(x, n, z, v, c, s);
}
void set_sr_g(Regs* R, uint32_t s) { set_sr(R, R->X, R->N, R->Z, R->V, R->C, s); }
uint32_t get_usp(Regs* R) { return R->S ? R->OSP : R->a7; }
void set_usp(Regs* R, uint32_t v) { if (R->S) R->OSP = v; else R->a7 = v; }
uint32_t rte(Regs* R) { uint32_t sr = pop2(R); uint32_t pc = pop4(R); set_sr_g(R, sr); return pc; }

// ---- арифметика с флагами ----
void addx(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
          uint32_t s, uint32_t d, uint32_t bits, uint32_t xi, uint32_t zi) {
    uint64_t full = uint64_t(d) + s + xi;
    uint64_t m = (uint64_t(1) << bits) - 1;
    uint32_t res = uint32_t(full & m);
    x = c = uint32_t(full >> bits & 1);
    v = ((s ^ res) & (d ^ res)) >> (bits - 1) & 1;
    n = res >> (bits - 1);
    z = res == 0 ? zi : 0;
    r = res;
}

void subx(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
          uint32_t s, uint32_t d, uint32_t bits, uint32_t xi, uint32_t zi) {
    uint64_t m = (uint64_t(1) << bits) - 1;
    uint32_t res = uint32_t((uint64_t(d) - s - xi) & m);
    x = c = uint64_t(s) + xi > d ? 1 : 0;
    v = ((s ^ d) & (res ^ d)) >> (bits - 1) & 1;
    n = res >> (bits - 1);
    z = res == 0 ? zi : 0;
    r = res;
}

namespace {
inline uint32_t mask_of(uint32_t bits) { return bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1; }
inline void nz(uint32_t r, uint32_t bits, uint32_t& n, uint32_t& z) { n = r >> (bits - 1) & 1; z = r == 0; }
}

void sh_lsl(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
            uint32_t d, uint32_t k, uint32_t bits, uint32_t xi) {
    uint32_t m = mask_of(bits); x = xi;
    if (k == 0) { c = 0; r = d; }
    else if (k <= bits) { uint64_t w = uint64_t(d) << k; r = uint32_t(w) & m; x = c = uint32_t(w >> bits & 1); }
    else { r = 0; x = c = 0; }
    v = 0; nz(r, bits, n, z);
}

void sh_lsr(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
            uint32_t d, uint32_t k, uint32_t bits, uint32_t xi) {
    x = xi;
    if (k == 0) { c = 0; r = d; }
    else if (k <= bits) { r = k >= 32 ? 0 : d >> k; x = c = d >> (k - 1) & 1; }
    else { r = 0; x = c = 0; }
    v = 0; nz(r, bits, n, z);
}

void sh_asr(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
            uint32_t d, uint32_t k, uint32_t bits, uint32_t xi) {
    uint32_t m = mask_of(bits); x = xi;
    int64_t sd = (d >> (bits - 1)) ? int64_t(d) - (int64_t(1) << bits) : int64_t(d);
    if (k == 0) { c = 0; r = d; }
    else if (k < bits) { r = uint32_t(sd >> k) & m; x = c = uint32_t(sd >> (k - 1) & 1); }
    else { r = sd < 0 ? m : 0; x = c = sd < 0 ? 1 : 0; }
    v = 0; nz(r, bits, n, z);
}

void sh_asl(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
            uint32_t d, uint32_t k, uint32_t bits, uint32_t xi) {
    uint32_t m = mask_of(bits); x = xi;
    if (k == 0) { c = 0; v = 0; r = d; }
    else if (k < bits) {
        uint64_t w = uint64_t(d) << k; r = uint32_t(w) & m; x = c = uint32_t(w >> bits & 1);
        uint32_t mk = m & ~((1u << (bits - k - 1)) - 1);
        uint32_t top = d & mk; v = (top != 0 && top != mk) ? 1 : 0;
    } else {
        r = 0; x = c = (k == bits) ? (d & 1) : 0; v = d != 0 ? 1 : 0;
    }
    nz(r, bits, n, z);
}

void sh_rol(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t d, uint32_t k, uint32_t bits) {
    uint32_t m = mask_of(bits); r = d;
    if (k) {
        uint32_t s = k % bits;
        if (s) r = uint32_t((uint64_t(d) << s | uint64_t(d) >> (bits - s)) & m);
        c = r & 1;
    } else c = 0;
    v = 0; nz(r, bits, n, z);
}

void sh_ror(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t d, uint32_t k, uint32_t bits) {
    uint32_t m = mask_of(bits); r = d;
    if (k) {
        uint32_t s = k % bits;
        if (s) r = uint32_t((uint64_t(d) >> s | uint64_t(d) << (bits - s)) & m);
        c = r >> (bits - 1) & 1;
    } else c = 0;
    v = 0; nz(r, bits, n, z);
}

void sh_roxl(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
             uint32_t d, uint32_t k, uint32_t bits, uint32_t xi) {
    r = d; x = xi;
    if (k) {
        uint32_t s = k % (bits + 1);
        if (s) {
            uint64_t w = uint64_t(x) << bits | d;
            uint64_t mm = (uint64_t(1) << (bits + 1)) - 1;
            w = (w << s | w >> (bits + 1 - s)) & mm;
            r = uint32_t(w & mask_of(bits)); x = uint32_t(w >> bits & 1);
        }
    }
    c = x; v = 0; nz(r, bits, n, z);
}

void sh_roxr(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c,
             uint32_t d, uint32_t k, uint32_t bits, uint32_t xi) {
    r = d; x = xi;
    if (k) {
        uint32_t s = k % (bits + 1);
        if (s) {
            uint64_t w = uint64_t(x) << bits | d;
            uint64_t mm = (uint64_t(1) << (bits + 1)) - 1;
            w = (w >> s | w << (bits + 1 - s)) & mm;
            r = uint32_t(w & mask_of(bits)); x = uint32_t(w >> bits & 1);
        }
    }
    c = x; v = 0; nz(r, bits, n, z);
}

void divu(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d,
          uint32_t ni, uint32_t zi, uint32_t ci) {
    if (s == 0) ms_fatal("DIVU на ноль", d);
    uint32_t q = d / s, rem = d % s;
    if (q < 0x10000u) { r = q | rem << 16; n = q >> 15 & 1; z = q == 0; v = 0; c = 0; return; }
    r = d; n = ni; z = zi; v = 1; c = ci;
}

void divs(uint32_t& r, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s16, uint32_t d,
          uint32_t ni, uint32_t zi, uint32_t ci) {
    int32_t s = int16_t(uint16_t(s16));
    if (s == 0) ms_fatal("DIVS на ноль", d);
    if (d == 0x80000000u && s == -1) { r = 0; n = 0; z = 1; v = 0; c = 0; return; }
    int32_t sd = int32_t(d);           // INT_MIN / -1 разобран выше; деление C — к нулю, как в Python-версии
    int32_t q = sd / s;
    int32_t rem = sd - q * s;
    if (q >= -0x8000 && q < 0x8000) {
        r = (uint32_t(q) & 0xFFFFu) | (uint32_t(rem) & 0xFFFFu) << 16;
        n = uint32_t(q) >> 15 & 1; z = q == 0; v = 0; c = 0; return;
    }
    r = d; n = ni; z = zi; v = 1; c = ci;
}

void chk(Regs* R, uint32_t bound16, uint32_t v16, uint32_t nxt) {
    int32_t v = int16_t(uint16_t(v16)), bound = int16_t(uint16_t(bound16));
    R->Z = v16 == 0; R->V = 0; R->C = 0;
    if (0 <= v && v <= bound) return;
    R->N = v < 0 ? 1 : 0;
    ms_fatal("CHK", nxt);
}

void abcd(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d, uint32_t xi, uint32_t zi) {
    int32_t res = int32_t(s & 0x0F) + int32_t(d & 0x0F) + int32_t(xi);
    int32_t vv = ~res;
    if (res > 9) res += 6;
    res += int32_t(s & 0xF0) + int32_t(d & 0xF0);
    c = res > 0x99 ? 1 : 0;
    if (c) res -= 0xA0;
    v = uint32_t(vv & res) >> 7 & 1;
    n = uint32_t(res) >> 7 & 1;
    res &= 0xFF;
    x = c; z = res == 0 ? zi : 0; r = uint32_t(res);
}

void sbcd(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t s, uint32_t d, uint32_t xi, uint32_t zi) {
    int32_t res = int32_t(d & 0x0F) - int32_t(s & 0x0F) - int32_t(xi);
    int32_t vv = ~res;
    if (uint32_t(res) > 9) res -= 6;
    res += int32_t(d & 0xF0) - int32_t(s & 0xF0);
    c = uint32_t(res) > 0x99 ? 1 : 0;
    if (c) res += 0xA0;
    res &= 0xFF;
    v = uint32_t(vv & res) >> 7 & 1;
    n = uint32_t(res) >> 7 & 1;
    x = c; z = res == 0 ? zi : 0; r = uint32_t(res);
}

void nbcd(uint32_t& r, uint32_t& x, uint32_t& n, uint32_t& z, uint32_t& v, uint32_t& c, uint32_t d, uint32_t xi, uint32_t zi) {
    uint32_t res = (0x9Au - d - xi) & 0xFFu;
    if (res != 0x9A) {
        uint32_t vv = ~res;
        if ((res & 0x0F) == 0x0A) res = (res & 0xF0) + 0x10;
        res &= 0xFF;
        v = (vv & res) >> 7 & 1;
        r = res; x = 1; n = res >> 7 & 1; z = res == 0 ? zi : 0; c = 1;
        return;
    }
    r = NONE; x = 0; n = res >> 7 & 1; z = zi; v = 0; c = 0;
}

}  // namespace ms
