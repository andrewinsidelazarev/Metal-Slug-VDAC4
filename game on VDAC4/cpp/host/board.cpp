// Плата на ПК для сверки с Python: один в один с python/mslug/hardware.py
// (ОЗУ, ПЗУ, LSPC, палитра, ввод-вывод, часы) и python/mslug/sound.py
// (два экземпляра звукового драйвера из mslug_audio_capture.dll).
#include "../ms_rt.h"
#include "../ms_board.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <filesystem>
#include <unordered_set>
#include <unordered_map>
#include <windows.h>
#ifdef MS_NATIVE_AUDIO
#include "native_sound.h"
#endif

namespace ms {

Inputs inputs;
uint32_t frame;
void (*on_frame)();

namespace {
std::string root;                       // папка проекта
std::vector<uint8_t> P, BIOS, RAM(0x10000), BACKUP(0x10000), M1, SM1, VROM;
uint16_t VRAM[0x10000];
uint16_t PAL[2][0x1000];
uint32_t graphics_origins[381][2]{};
uint32_t graphics_writer=0,graphics_owner=0;

std::vector<uint8_t> read_file(const std::string& path) {
    std::vector<uint8_t> v;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { std::fprintf(stderr, "нет файла %s\n", path.c_str()); std::exit(2); }
    std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    v.resize(size_t(n));
    if (std::fread(v.data(), 1, v.size(), f) != v.size()) std::exit(2);
    std::fclose(f);
    return v;
}
std::vector<uint8_t> swap16(const uint8_t* p, size_t n) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; i += 2) { v[i] = p[i + 1]; v[i + 1] = p[i]; }
    return v;
}

// ---- звук: два драйвера (музыка, эффекты) ----
#ifdef MS_NATIVE_AUDIO
mslug::NativeSound sound_driver;
const double RATE=55555.0,PER_FRAME=RATE/59.185;
double due;uint64_t done;int bios_sel=1;int volume[2]={8,8};
void sound_frame(){due+=PER_FRAME;done=uint64_t(due);sound_driver.advance(uint32_t(done));}
unsigned sound_reply(){if(double(done)<due+PER_FRAME)done+=4;sound_driver.advance(uint32_t(done));return sound_driver.reply();}
void sound_command(unsigned v){sound_driver.command(uint8_t(v),uint32_t(done));}
void sound_select_bios(int b){if(b!=bios_sel){bios_sel=b;sound_driver.reset(b!=0);}}
#else
struct Driver {
    HMODULE dll{};
    void (*init)(const uint8_t*, const uint8_t*, const uint8_t*){};
    void (*reset)(int){};
    void (*command)(unsigned){};
    unsigned (*render)(int16_t*, unsigned){};
    unsigned (*reply)(){};
    bool load(const std::string& path) {
        dll = LoadLibraryA(path.c_str());
        if (!dll) return false;
        init = reinterpret_cast<decltype(init)>(GetProcAddress(dll, "ms_capture_init"));
        reset = reinterpret_cast<decltype(reset)>(GetProcAddress(dll, "ms_capture_reset"));
        command = reinterpret_cast<decltype(command)>(GetProcAddress(dll, "ms_capture_command"));
        render = reinterpret_cast<decltype(render)>(GetProcAddress(dll, "ms_capture_render"));
        reply = reinterpret_cast<decltype(reply)>(GetProcAddress(dll, "ms_capture_reply"));
        return init && reset && command && render && reply;
    }
};
Driver drv[2];
unsigned ndrv;
const double RATE = 55555.0, PER_FRAME = RATE / 59.185;
double due; uint64_t done;
int bios_sel = 1;
bool prefix; unsigned last;
int volume[2] = {8, 8};
int16_t sbuf[8192 * 2];

void sound_render(long n) {
    if (n <= 0) return;
    if (n > 8192) n = 8192;
    for (unsigned k = 0; k < ndrv; ++k) drv[k].render(sbuf, unsigned(n));
    done += uint64_t(n);
}
bool no_sound = std::getenv("MS_NO_SOUND") != nullptr;    // замер скорости одной логики
void sound_frame() { due += PER_FRAME; if (no_sound) { done = uint64_t(due); return; } sound_render(long(uint64_t(due) - done)); }
unsigned sound_reply() {
    if (double(done) < due + PER_FRAME) sound_render(4);
    return drv[last].reply() & 0xFF;
}
void sound_command(unsigned v) {
    v &= 0xFF;
    if (ndrv == 1) { drv[0].command(v); return; }
    bool sfx_prefix = v == 0x10 || v == 0x11;
    unsigned targets[2]; unsigned nt = 0;
    if (prefix || sfx_prefix || v == 0x0F) targets[nt++] = 1;
    else if (v == 0x02 || (v >= 0x20 && v <= 0x2C)) targets[nt++] = 0;
    else { targets[nt++] = 0; targets[nt++] = 1; }
    prefix = sfx_prefix && !prefix;
    for (unsigned i = 0; i < nt; ++i) drv[targets[i]].command(v);
    last = targets[0];
}
void sound_select_bios(int b) {
    if (b != bios_sel) { bios_sel = b; for (unsigned k = 0; k < ndrv; ++k) drv[k].reset(b); }
}
#endif

// ---- плата ----
struct Board {
    int bios_vectors = 1, backup_locked = 1, fix_bios = 1, pal_bank = 0;
    uint32_t bank = 0;
    uint32_t vaddr = 0, vmod = 1, anim_speed = 0, anim_frames = 0, anim_disabled = 0, anim_counter = 0, vline = 0;
    uint32_t rtc_clk = 0, rtc_stb = 0, rtc_cmd = 0, rtc_mode = 0;
    uint64_t rtc_reg = 0;
    uint64_t rtc_half = 12000000 / 64 / 2;
    uint64_t clock = 0;
} hw;

uint32_t bcd(int v) { return uint32_t((v / 10) << 4 | v % 10); }
uint64_t rtc_now() {
    std::time_t t = std::time(nullptr); std::tm lt; localtime_s(&lt, &t);
    return uint64_t(bcd(lt.tm_sec)) | uint64_t(bcd(lt.tm_min)) << 8 | uint64_t(bcd(lt.tm_hour)) << 16 |
           uint64_t(bcd(lt.tm_mday)) << 24 | uint64_t(lt.tm_wday) << 32 | uint64_t(lt.tm_mon + 1) << 36 |
           uint64_t(bcd(lt.tm_year % 100)) << 40;
}
void rtc_write(uint32_t v) {
    uint32_t din = v & 1, clk = v >> 1 & 1, stb = v >> 2 & 1;
    if (clk && !hw.rtc_clk) {
        hw.rtc_cmd = (hw.rtc_cmd >> 1) | din << 3;
        if (hw.rtc_mode == 1) hw.rtc_reg = (hw.rtc_reg >> 1) | uint64_t(din) << 47;
    }
    if (stb && !hw.rtc_stb) {
        uint32_t c = hw.rtc_cmd & 0xF;
        hw.rtc_mode = c;
        static const uint64_t div[4] = {64, 256, 2048, 4096}, mul[4] = {1, 10, 30, 60};
        if (c == 3) hw.rtc_reg = rtc_now();
        else if (c >= 4 && c <= 7) hw.rtc_half = 12000000 / div[c - 4] / 2;
        else if (c >= 8 && c <= 0xB) hw.rtc_half = 12000000 * mul[c - 8] / 2;
    }
    hw.rtc_clk = clk; hw.rtc_stb = stb;
}
uint32_t status_a() {
    uint32_t v = 0x3F;
    if (inputs.coin1) v &= ~1u;
    if (inputs.coin2) v &= ~2u;
    if (inputs.service) v &= ~4u;
    if ((hw.clock / hw.rtc_half) & 1) v |= 0x40;
    uint64_t d = hw.rtc_mode == 1 ? (hw.rtc_reg & 1) : ((hw.clock / 6000000) & 1);
    if (d) v |= 0x80;
    return v;
}
uint32_t status_b() {
    uint32_t v = 0x7F;
    if (inputs.start1) v &= ~1u;
    if (inputs.select1) v &= ~2u;
    if (inputs.start2) v &= ~4u;
    if (inputs.select2) v &= ~8u;
    return v | 0x80;
}
uint32_t io_r8(uint32_t a) {
    uint32_t k = a & 0xFE0000;
    if (k == 0x300000) {
        if (!(a & 1)) return ~uint32_t(inputs.p1) & 0xFF;
        if (a & 0x80) return 0x3F | (inputs.test ? 0 : 0x80);
        return 0xFF;
    }
    if (k == 0x320000) return (a & 1) ? status_a() : sound_reply();
    if (k == 0x340000) return (a & 1) ? 0xFF : (~uint32_t(inputs.p2) & 0xFF);
    if (k == 0x380000) return (a & 1) ? 0xFF : status_b();
    return 0xFF;
}
void io_w8(uint32_t a, uint32_t v) {
    uint32_t k = a & 0xFE0000;
    if (k == 0x320000) { if (!(a & 1)) sound_command(v); }
    else if (k == 0x380000) { if ((a & 0x7F) == 0x51) rtc_write(v); }
    else if (k == 0x3A0000 && (a & 1)) {
        uint32_t bit = a >> 4 & 1, sel = a >> 1 & 7;
        if (sel == 1) hw.bios_vectors = bit ? 0 : 1;
        else if (sel == 5) { hw.fix_bios = bit ? 0 : 1; sound_select_bios(hw.fix_bios); }
        else if (sel == 6) hw.backup_locked = bit ? 0 : 1;
        else if (sel == 7) hw.pal_bank = bit ? 0 : 1;
    }
}
uint32_t lspc_r(uint32_t a) {
    uint32_t r = a & 6;
    if (r == 0 || r == 2) { uint32_t v = hw.vaddr; return VRAM[(v & 0x8000) ? (0x8000 | (v & 0x7FF)) : v]; }
    if (r == 4) return hw.vmod;
    hw.vline = (hw.vline + 1) % 264;
    uint32_t v = hw.vline + 0x100;
    if (v >= 0x200) v -= 264;
    return (v << 7 | (hw.anim_counter & 7)) & 0xFFFF;
}
void lspc_w(uint32_t a, uint32_t v) {
    uint32_t r = a & 0xE;
    if (r == 0) hw.vaddr = v;
    else if (r == 2) {
        uint32_t s = hw.vaddr;
        if(s<381*64){graphics_origins[s/64][0]=graphics_writer;graphics_origins[s/64][1]=graphics_owner;}
        VRAM[(s & 0x8000) ? (0x8000 | (s & 0x7FF)) : s] = uint16_t(v);
        hw.vaddr = (s & 0x8000) | ((s + hw.vmod) & 0x7FFF);
    } else if (r == 4) hw.vmod = v;
    else if (r == 6) { hw.anim_speed = v >> 8; hw.anim_disabled = (v & 8) ? 1 : 0; }
}
}  // namespace

// Учёт страниц ПЗУ программы (2 КБ), которые читает логика: env MS_PROM_PAGES=<файл> — при выходе
// строки «страница первый_кадр число_чтений» (для набора страниц, который держать в памяти на VDAC4).
namespace prom_use {
uint32_t first[1024], count[1024];
bool on = std::getenv("MS_PROM_PAGES") != nullptr;
// Модель кэшей VDAC4 (env MS_PROM_SIM=<файл>): кэш строк Regs::rom (512 × 8 байт, сброс при
// вытеснении страницы, раз в кадр board_rom_age) перед PagedRom (LRU) разных размеров.
struct Sim {
    unsigned shift, slots;
    std::vector<int> dir, page_of; std::vector<uint32_t> used;
    uint32_t clock = 0, tag[512], line_page[512];
    uint64_t misses = 0; uint32_t window_start = 0, window_misses = 0, worst = 0, worst_frame = 0;
    Sim(unsigned s, unsigned n) : shift(s), slots(n), dir(2097152u >> s, -1), page_of(n, -1), used(n, 0) {
        for (auto& t : tag) t = ~0u;
    }
    void count(uint32_t f) {
        if (f - window_start >= 300) { window_start = f - f % 300; window_misses = 0; }
        if (++window_misses > worst) { worst = window_misses; worst_frame = window_start; }
    }
    void access(uint32_t a, uint32_t o, uint32_t f) {
        const unsigned slot = ((a >> 3) ^ (a >> 12)) & 511;
        if (tag[slot] == a >> 3) return;
        const unsigned page = o >> shift;
        int at = dir[page];
        if (at < 0) {
            ++misses; count(f);
            unsigned v = 0;
            for (unsigned i = 0; i < slots; ++i) { if (page_of[i] < 0) { v = i; break; } if (int32_t(used[i] - used[v]) < 0) v = i; }
            if (page_of[v] >= 0) { dir[page_of[v]] = -1; for (auto& t : tag) t = ~0u; }
            page_of[v] = int(page); dir[page] = int(v); at = int(v);
        }
        used[at] = ++clock; tag[slot] = a >> 3; line_page[slot] = page;
    }
    void age() { for (unsigned i = 0; i < 512; ++i) if (tag[i] != ~0u && dir[line_page[i]] >= 0) used[dir[line_page[i]]] = ++clock; }
};
std::vector<Sim> sims;
bool sim_on = std::getenv("MS_PROM_SIM") != nullptr;
uint32_t sim_frame = ~0u;
inline void sim(uint32_t a, uint32_t o) {
    if (!sim_on) return;
    if (sims.empty()) for (unsigned kb : {128u, 192u, 256u, 320u, 384u, 512u}) { sims.emplace_back(11, kb / 2); if (kb <= 256) sims.emplace_back(9, kb * 2); }
    if (ms::frame != sim_frame) { sim_frame = ms::frame; for (auto& m : sims) m.age(); }
    for (auto& m : sims) m.access(a, o, ms::frame);
}
inline void touch(uint32_t o, uint32_t a = ~0u) {
    sim(a == ~0u ? o : a, o);
    if (!on) return;
    const unsigned p = (o >> 11) & 1023;
    if (!count[p]) first[p] = ms::frame;
    ++count[p];
}
struct Dump {
    ~Dump() {
        if (sim_on) if (FILE* f = std::fopen(std::getenv("MS_PROM_SIM"), "w")) {
            for (auto& m : sims) std::fprintf(f, "page %u B, cache %u KB: misses %llu, worst 300-frame window %u (frame %u)\n",
                1u << m.shift, (m.slots << m.shift) / 1024, (unsigned long long)m.misses, m.worst, m.worst_frame);
            std::fclose(f);
        }
        if (!on) return;
        if (FILE* f = std::fopen(std::getenv("MS_PROM_PAGES"), "w")) {
            for (unsigned p = 0; p < 1024; ++p) if (count[p]) std::fprintf(f, "%u %u %u\n", p, first[p], count[p]);
            std::fclose(f);
        }
    }
} dump;
}
uint32_t board_r16(uint32_t a) {
    if (a < 0x100000) {
        if (a < 0x80 && hw.bios_vectors) return uint32_t(BIOS[a]) << 8 | BIOS[a + 1];
        prom_use::touch(a, a);
        return uint32_t(P[a]) << 8 | P[a + 1];
    }
    if (a < 0x200000) { uint32_t o = a & 0xFFFF; return uint32_t(RAM[o]) << 8 | RAM[o + 1]; }
    if (a < 0x300000) { uint32_t o = 0x100000 + ((hw.bank + (a - 0x200000)) % 0x100000); prom_use::touch(o, a); return uint32_t(P[o]) << 8 | P[o + 1]; }
    if ((a & 0xFE0000) == 0x3C0000) return lspc_r(a);
    if (a < 0x400000) return io_r8(a) << 8 | io_r8(a | 1);
    if (a < 0x800000) return PAL[hw.pal_bank][(a >> 1) & 0xFFF];
    if (a >= 0xC00000 && a < 0xD00000) { uint32_t o = a & 0x1FFFF; return uint32_t(BIOS[o]) << 8 | BIOS[o + 1]; }
    if (a >= 0xD00000 && a < 0xE00000) { uint32_t o = a & 0xFFFF; return uint32_t(BACKUP[o]) << 8 | BACKUP[o + 1]; }
    return 0xFFFF;
}
// Кэш строк ПЗУ (Regs::rom) есть только на VDAC4: здесь ПЗУ целиком в памяти
const uint8_t* board_rom_line(uint32_t) { return nullptr; }
uint32_t board_r8(uint32_t a) {
    if (a >= 0x80 && a < 0x100000) { prom_use::touch(a, a); return P[a]; }
    if (a >= 0x300000 && a < 0x400000 && (a & 0xFE0000) != 0x3C0000) return io_r8(a);
    uint32_t w = board_r16(a & 0xFFFFFE);
    return (a & 1) ? (w & 0xFF) : (w >> 8);
}
void board_w16(uint32_t a, uint32_t v) {
    if (a >= 0x100000 && a < 0x200000) { uint32_t o = a & 0xFFFF; RAM[o] = uint8_t(v >> 8); RAM[o + 1] = uint8_t(v); }
    else if ((a & 0xFE0000) == 0x3C0000) lspc_w(a, v);
    else if (a >= 0x400000 && a < 0x800000) PAL[hw.pal_bank][(a >> 1) & 0xFFF] = uint16_t(v);
    else if (a >= 0x300000 && a < 0x400000) { io_w8(a, v >> 8); io_w8(a | 1, v & 0xFF); }
    else if (a >= 0x200000 && a < 0x300000) { if (a >= 0x2FFFF0) hw.bank = (v & 7) << 20; }
    else if (a >= 0xD00000 && a < 0xE00000) { if (!hw.backup_locked) { uint32_t o = a & 0xFFFF; BACKUP[o] = uint8_t(v >> 8); BACKUP[o + 1] = uint8_t(v); } }
}
void board_w16_graphics(uint32_t a,uint32_t v,uint32_t writer,uint32_t owner) {
    graphics_writer=writer;graphics_owner=owner;board_w16(a,v);
    graphics_writer=graphics_owner=0;
}
void board_graphics_capture(const char* folder,uint32_t number) {
    std::filesystem::create_directories(folder);
    auto path=std::filesystem::path(folder)/("scene-"+std::to_string(number)+".bin");
    FILE* file=std::fopen(path.string().c_str(),"wb");if(!file)std::abort();
    uint32_t h[16]{};std::memcpy(h,"MSSCENE1",8);h[2]=1;h[3]=number;
    h[4]=64;h[5]=sizeof VRAM;h[6]=h[4]+h[5];h[7]=sizeof graphics_origins;
    h[8]=h[6]+h[7];h[9]=sizeof PAL;h[10]=h[8]+h[9];h[11]=unsigned(RAM.size());
    h[12]=hw.pal_bank;h[13]=hw.fix_bios;h[14]=hw.anim_counter;h[15]=h[10]+h[11];
    auto write=[&](const void* p,size_t n){if(std::fwrite(p,1,n,file)!=n)std::abort();};
    write(h,sizeof h);write(VRAM,sizeof VRAM);write(graphics_origins,sizeof graphics_origins);
    write(PAL,sizeof PAL);write(RAM.data(),RAM.size());std::fclose(file);
}
void board_graphics_catalogue(const char* path) {
    // Offline collection at the native object boundary. Coordinates/shrink
    // never enter the resource key. Background columns retain their complete
    // map height; sticky shape chains become complete animation frames.
    static FILE* out=nullptr;static std::unordered_set<std::string> known;
    if(!out){out=std::fopen(path,"wb");if(!out)std::abort();if(std::fwrite("MSOBJC01",1,8,out)!=8)std::abort();}
    auto u16=[](std::string& s,uint16_t v){s.push_back(char(v));s.push_back(char(v>>8));};
    auto u32=[](std::string& s,uint32_t v){for(unsigned n=0;n<4;++n)s.push_back(char(v>>(n*8)));};
    unsigned rows=0;
    for(unsigned n=0;n<381;){
        uint16_t ctl=VRAM[0x8200+n];if(!(ctl&64))rows=ctl&63;
        if(!rows){++n;continue;}
        uint32_t writer=graphics_origins[n][0],owner=graphics_origins[n][1];
        unsigned kind=!writer?3:writer>=0x51000&&writer<0x52000?0:n>=301?2:1;
        unsigned last=n;
        if(kind!=0)while(last+1<381&&(VRAM[0x8200+last+1]&64)&&
            !(graphics_origins[last+1][0]>=0x51000&&graphics_origins[last+1][0]<0x52000))++last;
        unsigned count=last-n+1,height=rows>32?32:rows;
        int slots[256];std::fill_n(slots,256,-1);std::vector<uint16_t> palettes;
        std::string key;u32(key,kind);u32(key,count);u32(key,height);
        for(unsigned col=n;col<=last;++col)for(unsigned row=0;row<height;++row){
            uint16_t tile=VRAM[col*64+row*2],attr=VRAM[col*64+row*2+1];unsigned p=attr>>8;
            if(slots[p]<0){slots[p]=int(palettes.size());palettes.push_back(uint16_t(p));}
            u16(key,tile);u16(key,uint16_t((attr&31)|(unsigned(slots[p])<<8)));
        }
        if(known.insert(key).second){
            std::string record;u32(record,frame);u32(record,writer);u32(record,owner);
            u32(record,unsigned(key.size()));u32(record,unsigned(palettes.size()));record+=key;
            for(uint16_t p:palettes)u16(record,p);
            for(uint16_t p:palettes)for(unsigned pen=0;pen<16;++pen)u16(record,PAL[hw.pal_bank][p*16+pen]);
            uint32_t bytes=uint32_t(record.size());
            if(std::fwrite(&bytes,4,1,out)!=1||std::fwrite(record.data(),1,bytes,out)!=bytes)std::abort();
        }
        n=last+1;
    }
    std::fflush(out);
}
void board_w8(uint32_t a, uint32_t v) {
    if (a >= 0x100000 && a < 0x200000) RAM[a & 0xFFFF] = uint8_t(v);
    else if ((a & 0xFE0000) == 0x3C0000) lspc_w(a & ~1u, v * 0x0101);
    else if (a >= 0x400000 && a < 0x800000) {
        uint16_t& p = PAL[hw.pal_bank][(a >> 1) & 0xFFF];
        p = (a & 1) ? uint16_t((p & 0xFF00) | v) : uint16_t((p & 0xFF) | v << 8);
    } else if (a >= 0x300000 && a < 0x400000) io_w8(a, v);
    else if (a >= 0x200000 && a < 0x300000) { if (a >= 0x2FFFF0) hw.bank = (v & 7) << 20; }
    else if (a >= 0xD00000 && a < 0xE00000) { if (!hw.backup_locked) BACKUP[a & 0xFFFF] = uint8_t(v); }
}

void board_vblank(Regs*) {
    if (!hw.anim_disabled) {
        if (hw.anim_frames == 0) { hw.anim_frames = hw.anim_speed; hw.anim_counter = (hw.anim_counter + 1) & 0xFF; }
        else --hw.anim_frames;
    }
    ++frame;
    hw.clock += 202752;
    hw.vline = 0;
    sound_frame();
    if (on_frame) on_frame();
}

void board_watchdog(uint32_t pc) {
    static uint32_t seen[64]; static unsigned n;
    for (unsigned i = 0; i < n; ++i) if (seen[i] == pc) return;
    if (n < 64) seen[n++] = pc;
    std::printf("[ms] ожидание без отметки: цикл %06X\n", unsigned(pc));
}

[[noreturn]] void board_fatal(const char* what, uint32_t value) {
    std::fprintf(stderr, "[ms] %s %06X\n", what, unsigned(value));
    std::fflush(stderr);
    std::abort();
}

void board_init() {
    char exe[MAX_PATH]; GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const char* env = std::getenv("MS_ROOT");
    root = env ? env : ".";
    std::string roms = root + "/build/roms/";
    auto raw = read_file(roms + "201-p1.p1");
    auto hi = swap16(raw.data() + 0x100000, 0x100000), lo = swap16(raw.data(), 0x100000);
    P = hi; P.insert(P.end(), lo.begin(), lo.end());
    auto b = read_file(roms + "sp-s2.sp1");
    BIOS = swap16(b.data(), b.size());
    M1 = read_file(roms + "201-m1.m1");
    SM1 = read_file(roms + "sm1.sm1");
    VROM = read_file(roms + "201-v1.v1");
    auto v2 = read_file(roms + "201-v2.v2");
    VROM.insert(VROM.end(), v2.begin(), v2.end());
#ifdef MS_NATIVE_AUDIO
    sound_driver.start(M1.data(),unsigned(M1.size()),nullptr);sound_driver.reset(true);
#else
    std::string dll = root + "/build/native/Release/mslug_audio_capture.dll";
    const char* cache = std::getenv("MS_CACHE");
    std::string copy = std::string(cache ? cache : (root + "/cache")) + "/mslug_audio_sfx_host.dll";
    CopyFileA(dll.c_str(), copy.c_str(), FALSE);
    if (!drv[0].load(dll)) { std::fprintf(stderr, "звуковая DLL\n"); std::exit(2); }
    ndrv = drv[1].load(copy) ? 2 : 1;
    for (unsigned k = 0; k < ndrv; ++k) { drv[k].init(M1.data(), SM1.data(), VROM.data()); drv[k].reset(1); }
#endif
}

void board_boot() {
    hw.bios_vectors = 0;
    hw.fix_bios = 0;
    sound_select_bios(0);
}

uint16_t* board_vram() { return VRAM; }
uint8_t* board_ram() { return RAM.data(); }

void board_patch_rom(uint32_t offset, const char* text, unsigned len) {
    if (offset + len <= P.size() && std::memcmp(&P[offset], text, len) == 0)
        std::memset(&P[offset], ' ', len);
}

// Запись столбцов со сжатием для каталога ZCOL (k27/zcol_extend.py): каждый кадр видимые столбцы LSPC со
// сжатием (обход как tools/pack_zcol.py read_capture), каждый набор (ряды, сжатие x/y, 32 слова SCB1) один раз —
// строкой «MS ZR id r x y p k00000000 mFFFFFFFF» с первыми 4 словами и «MS ZC id» с остальными; в конце
// «MS ZN id кадров первый_кадр». Фаза анимации — первой встречи (zcol_extend перебирает все 8).
struct ZcolSeen { uint32_t id, frames, first; };
static FILE* zcol_out = nullptr;
static std::unordered_map<std::string, ZcolSeen>* zcol_seen = nullptr;
static uint32_t zcol_next = 0;
}  // namespace ms
namespace dlsim { void frame(uint32_t, const uint16_t*, const uint32_t (*)[2], const uint16_t*, bool, uint8_t); }
namespace ms {
// Список FT812 игры по кадру (cpp/host/dlsim.cpp, MS_DLSIM).
void board_dlsim() { dlsim::frame(frame, VRAM, graphics_origins, PAL[hw.pal_bank], hw.fix_bios != 0, uint8_t(hw.anim_counter)); }
unsigned zcol_visible = 0;   // видимых столбцов со сжатием в последнем кадре
void board_zcol_record(const char* path) {
    zcol_visible = 0;
    if (!zcol_out) {
        zcol_out = std::fopen(path, "w");
        if (!zcol_out) std::abort();
        zcol_seen = new std::unordered_map<std::string, ZcolSeen>();
    }
    unsigned x = 0, y = 0, rows = 0, zx = 0, zy = 0;
    for (unsigned c = 0; c < 381; ++c) {
        const uint16_t control = VRAM[0x8200 + c], zoom = VRAM[0x8000 + c];
        if (control & 64) {
            x = (x + zx + 1) & 511;
            zx = zoom >> 8 & 15;
        } else {
            x = VRAM[0x8400 + c] >> 7;
            y = (512 - (control >> 7)) & 511;
            rows = control & 63;
            zx = zoom >> 8 & 15;
            zy = zoom & 255;
        }
        const int xs = x > 496 ? int(x) - 512 : int(x);
        if (!rows || (zx == 15 && zy == 255) || xs >= 312 || xs + int(zx) + 1 <= 8) continue;
        const unsigned height = (rows < 32 ? rows : 32) * 16;
        bool visible = false;
        for (unsigned line = 0; line < 224 && !visible; ++line) visible = ((line + 16 - y) & 511) < height;
        if (!visible) continue;
        ++zcol_visible;
        uint32_t tiles[32];
        for (unsigned t = 0; t < 32; ++t) tiles[t] = VRAM[c * 64 + t * 2] | uint32_t(VRAM[c * 64 + t * 2 + 1]) << 16;
        std::string key(reinterpret_cast<const char*>(tiles), sizeof tiles);
        key.push_back(char(rows));
        key.push_back(char(zx));
        key.push_back(char(zy));
        auto found = zcol_seen->find(key);
        if (found != zcol_seen->end()) {
            ++found->second.frames;
            continue;
        }
        const uint32_t id = zcol_next++;
        zcol_seen->emplace(key, ZcolSeen{id, 1, frame});
        std::fprintf(zcol_out, "MS ZR %u r%u x%u y%u p%u k00000000 mFFFFFFFF", id, rows, zx, zy, hw.anim_counter & 7);
        for (unsigned t = 0; t < 4; ++t) std::fprintf(zcol_out, " %08X", tiles[t]);
        std::fputc('\n', zcol_out);
        for (unsigned t = 4; t < 32; t += 10) {
            std::fprintf(zcol_out, "MS ZC %u", id);
            for (unsigned k = t; k < t + 10 && k < 32; ++k) std::fprintf(zcol_out, " %08X", tiles[k]);
            std::fputc('\n', zcol_out);
        }
    }
}
void board_zcol_finish() {
    if (!zcol_out) return;
    for (const auto& item : *zcol_seen)
        std::fprintf(zcol_out, "MS ZN %u %u %u\n", item.second.id, item.second.frames, item.second.first);
    std::fclose(zcol_out);
    zcol_out = nullptr;
}

int sound_volume(int which) { return volume[which]; }
void sound_set_volume(int which, int level) {
    volume[which] = level < 0 ? 0 : level > VOL_LEVELS ? VOL_LEVELS : level;
}

}  // namespace ms
