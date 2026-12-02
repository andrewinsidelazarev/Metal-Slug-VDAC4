// Проверка C++-версии на ПК: N кадров со сценарием нажатий, по кадру — хэши
// ОЗУ (без стека $F000-$F2FF) и видеопамяти, как python -m mslug.headless --hash.
//   ms_host <кадров> [сценарий]
#include "../ms_rt.h"
#include "../ms_board.h"
#include "ms_imports.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ms {
void board_zcol_record(const char* path);
void board_zcol_finish();
extern unsigned zcol_visible;
void board_dlsim();
}

namespace {

// ---- MD5 (RFC 1321) ----
struct Md5 {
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
    std::string hex12() {
        uint64_t bits = len * 8;
        uint8_t pad = 0x80; update(&pad, 1);
        uint8_t z = 0; while (fill != 56) update(&z, 1);
        uint8_t l[8]; for (int i = 0; i < 8; ++i) l[i] = uint8_t(bits >> (8 * i));
        update(l, 8);
        char s[33];
        for (int i = 0; i < 16; ++i) std::snprintf(s + i * 2, 3, "%02x", (h[i / 4] >> (8 * (i % 4))) & 0xFF);
        return std::string(s, 12);
    }
};

// ---- сценарий нажатий (python/mslug/inputs.py) ----
struct Event { uint32_t s, e; std::vector<std::pair<int, uint8_t>> buttons; };
std::vector<Event> script;
enum { F_P1, F_P2, F_START1, F_START2, F_SELECT1, F_COIN1, F_COIN2, F_SERVICE, F_TEST };
void load_script(const char* path) {
    struct Name { const char* n; int f; uint8_t bit; };
    static const Name names[] = {
        {"up", F_P1, 1}, {"down", F_P1, 2}, {"left", F_P1, 4}, {"right", F_P1, 8},
        {"a", F_P1, 16}, {"b", F_P1, 32}, {"c", F_P1, 64}, {"d", F_P1, 128},
        {"p2up", F_P2, 1}, {"p2down", F_P2, 2}, {"p2left", F_P2, 4}, {"p2right", F_P2, 8},
        {"p2a", F_P2, 16}, {"p2b", F_P2, 32}, {"p2c", F_P2, 64}, {"p2d", F_P2, 128},
        {"start", F_START1, 1}, {"start2", F_START2, 1}, {"select", F_SELECT1, 1},
        {"coin", F_COIN1, 1}, {"coin2", F_COIN2, 1}, {"service", F_SERVICE, 1}, {"test", F_TEST, 1}};
    FILE* f = std::fopen(path, "r");
    if (!f) { std::fprintf(stderr, "нет сценария %s\n", path); std::exit(2); }
    char line[256];
    while (std::fgets(line, sizeof line, f)) {
        char* hash = std::strchr(line, '#'); if (hash) *hash = 0;
        char range[64], btn[128];
        if (std::sscanf(line, "%63s %127s", range, btn) != 2) continue;
        Event ev{};
        char* dash = std::strchr(range, '-');
        ev.s = uint32_t(std::atoi(range));
        ev.e = dash ? uint32_t(std::atoi(dash + 1)) : ev.s + 5;
        for (char* tok = std::strtok(btn, "+"); tok; tok = std::strtok(nullptr, "+"))
            for (auto& n : names) if (!std::strcmp(n.n, tok)) ev.buttons.push_back({n.f, n.bit});
        script.push_back(ev);
    }
    std::fclose(f);
}
void apply(uint32_t frame) {
    ms::Inputs in{};
    for (auto& ev : script) if (ev.s <= frame && frame <= ev.e)
        for (auto& b : ev.buttons) {
            switch (b.first) {
                case F_P1: in.p1 |= b.second; break;
                case F_P2: in.p2 |= b.second; break;
                case F_START1: in.start1 |= b.second; break;
                case F_START2: in.start2 |= b.second; break;
                case F_SELECT1: in.select1 |= b.second; break;
                case F_COIN1: in.coin1 |= b.second; break;
                case F_COIN2: in.coin2 |= b.second; break;
                case F_SERVICE: in.service |= b.second; break;
                case F_TEST: in.test |= b.second; break;
            }
        }
    ms::inputs = in;
}

uint32_t frames;
std::chrono::steady_clock::time_point started;

// MS_BOT=<seed>: игрок-автомат вместо сценария (для записи сцен всей игры, k27). Следит за миссией (ОЗУ $6ECF),
// камерой x ($6F50) и y ($6F54); без продвижения 900 кадров меняет режим по кругу: вправо, влево, вверх,
// вправо с прыжками, влево с прыжками. Всегда стреляет короткими нажатиями, иногда прыгает и бросает гранату,
// бросает монеты и жмёт старт (продолжение после конца игры с того же места).
struct Bot {
    uint32_t rng=1,last_key=0,still=0,mode=0,burst=0;uint8_t aim=0,extra=0;
    uint32_t next(){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
    void step(uint32_t f){
        uint8_t* r=ms::board_ram();
        // MS_BOT_MISSION=k: на первом переходе из миссии 1 номер следующей миссии подменяется на k (0..5).
        static const char* jump=std::getenv("MS_BOT_MISSION");
        static bool jumped=false;
        // Формат «k:L[:at]»: k — номер миссии ($6ECF), L — номер уровня ($6ECE и $281), at — на каком номере
        // миссии подменять (по умолчанию 1, т.е. на переходе после миссии 1).
        if(jump&&!jumped){unsigned k=0,l=0,at=1;std::sscanf(jump,"%u:%u:%u",&k,&l,&at);
            // at >= 1000 — номер кадра: подмена до перехода (игра прибавит единицу и загрузит следующий уровень).
            if(at>=1000?f==at:r[0x6ECF]==at){r[0x6ECF]=uint8_t(k);r[0x6ECE]=uint8_t(l);r[0x281]=uint8_t(l);if(at>=1000)r[0x6ED0]=uint8_t(k);jumped=true;}}
        const uint32_t key=uint32_t(r[0x6ECF])<<24^(uint32_t(r[0x6F50])<<16|r[0x6F51]<<8)^(uint32_t(r[0x6F54])<<12|r[0x6F55]<<4);
        if(key!=last_key){last_key=key;still=0;}
        else if(++still%900==0)mode=(mode+1)%5;
        if(!burst){burst=20+next()%40;const uint32_t x=next()%100;
            aim=x<22?1:x<28?2:0;                       // 1 вверх, 2 вниз
            extra=x%7==0?64:x%5==0?32:0;}               // граната C ($40) или прыжок B ($20)
        --burst;
        static const uint8_t dirs[5]={8,4,1,8,4};       // вправо, влево, вверх, вправо, влево
        uint8_t p=dirs[mode];
        if(mode>=2&&(f&31)<6)p|=32;                     // в режимах 2-4 прыжки
        if(aim==1&&mode!=2)p|=1;
        if(aim==2)p|=2;
        if((f&7)<4)p|=16|extra;                         // A (огонь) и B/C нажатиями
        ms::Inputs in{};
        in.p1=f<1200?0:p;
        in.coin1=(f>=600&&f<606)||(f>=700&&f<706)||(f>=3000&&f%900<5);
        in.start1=(f>=800&&f<806)||(f>=1500&&f%240<5);
        // MS_BOT_2P: второй игрок повторяет первого, монеты и старт за обоих (концовка на двоих, k29).
        static const bool two=std::getenv("MS_BOT_2P")!=nullptr;
        if(two){in.p2=in.p1;in.coin2=in.coin1;in.start2=(f>=830&&f<836)||(f>=1500&&f%240<5);}
        // MS_BOT_QUIET=<кадр>: с этого кадра никаких нажатий (смотреть концовку без монет и старта, k29).
        static const unsigned quiet=std::getenv("MS_BOT_QUIET")?unsigned(std::atoi(std::getenv("MS_BOT_QUIET"))):0;
        if(quiet&&f>=quiet)in=ms::Inputs{};
        ms::inputs=in;
    }
};
Bot* bot=nullptr;

void on_frame() {
    uint32_t f = ms::frame;
    if (bot) bot->step(f); else apply(f);
    if(const char* catalogue=std::getenv("MS_NATIVE_OBJECT_CATALOGUE"))ms::board_graphics_catalogue(catalogue);
    static const char* zcol=std::getenv("MS_ZCOL_OUT");
    if(zcol)ms::board_zcol_record(zcol);
    static const bool dlsim=std::getenv("MS_DLSIM")!=nullptr;
    if(dlsim)ms::board_dlsim();
    // MS_SCENE_EVERY=N (с MS_NATIVE_SCENE_DIR): снимок сцены каждые N кадров.
    static const char* every=std::getenv("MS_SCENE_EVERY");
    if(every){static const char* dir=std::getenv("MS_NATIVE_SCENE_DIR");const unsigned n=unsigned(std::atoi(every));
        if(dir&&n&&f%n==0)ms::board_graphics_capture(dir,f);}
    // MS_PROGRESS: вместо хэшей кадра раз в 60 кадров — номер миссии, камера X, режим BIOS (байты ОЗУ как есть).
    // MS_RAM_DUMP=каталог: ОЗУ игры каждые 600 кадров в файлы ram-<кадр>.bin (поиск переменных, k27).
    static const char* ramdir=std::getenv("MS_RAM_DUMP");
    static const unsigned ram_from=std::getenv("MS_RAM_FROM")?unsigned(std::atoi(std::getenv("MS_RAM_FROM"))):0;
    static const unsigned ram_step=std::getenv("MS_RAM_STEP")?unsigned(std::atoi(std::getenv("MS_RAM_STEP"))):600;
    if(ramdir&&f>=ram_from&&f%ram_step==0){char path[512];std::snprintf(path,sizeof path,"%s/ram-%u.bin",ramdir,unsigned(f));
        if(FILE* o=std::fopen(path,"wb")){std::fwrite(ms::board_ram(),1,0x10000,o);std::fclose(o);}}
    static const bool progress=std::getenv("MS_PROGRESS")!=nullptr;
    if(progress){
        const uint8_t* r=ms::board_ram();
        static const bool dump=std::getenv("MS_PROGRESS_DUMP")!=nullptr;
        if(dump&&f%60==0){std::printf("D %u",unsigned(f));for(unsigned i=0x6F40;i<0x6F70;++i)std::printf(" %02X",r[i]);std::printf("\n");}
        static unsigned zmax=0;
        if(ms::zcol_visible>zmax)zmax=ms::zcol_visible;   // наибольшее число видимых столбцов со сжатием за 60 кадров
        if(f%60==0){std::printf("P %u m%02X x%02X%02X y%02X%02X b%02X mode%u z%u\n",unsigned(f),r[0x6ECF],
                              r[0x6F50],r[0x6F51],r[0x6F54],r[0x6F55],r[0xFDAF],bot?bot->mode:0u,zmax);zmax=0;}
        if(f>=frames){ms::board_zcol_finish();std::fflush(stdout);std::exit(0);}
        return;
    }
    if(const char* folder=std::getenv("MS_NATIVE_SCENE_DIR"))
        if(f==950||f==1500||f==2000||f==3000||f==12000||f==14982)ms::board_graphics_capture(folder,f);
    Md5 ram; ram.update(ms::board_ram(), 0xF000); ram.update(ms::board_ram() + 0xF300, 0x10000 - 0xF300);
    Md5 vram; vram.update(reinterpret_cast<const uint8_t*>(ms::board_vram()), 0x20000);
    std::printf("%u %s %s\n", unsigned(f), ram.hex12().c_str(), vram.hex12().c_str());
    if (f >= frames) {
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::fprintf(stderr, "[ms] %u кадров за %.2f с: %.0f кадр/с\n", unsigned(f), s, f / s);
        std::fflush(stdout);
        std::exit(0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    frames = argc > 1 ? uint32_t(std::atoi(argv[1])) : 300;
    if (argc > 2) load_script(argv[2]);
    if (const char* seed = std::getenv("MS_BOT")) { static Bot b; b.rng = uint32_t(std::atoi(seed)) * 2654435761u | 1; bot = &b; }
    ms::board_init();
    ms::on_frame = on_frame;
    started = std::chrono::steady_clock::now();
    // общая таблица адресов: на ПК все модули в одной программе
    static void* funcs[ms::MS_FUNC_COUNT];
    ms::ms_funcs = funcs;
    ms::ms_register_app(funcs);
    ms::ms_register_modules(funcs);
    for (unsigned i = 0; i < ms::MS_FUNC_COUNT; ++i)
        if (!funcs[i]) { std::fprintf(stderr, "[ms] пустой номер %u в таблице\n", i); return 2; }
    static ms::Regs regs{};
    regs.S = 1; regs.IPL = 7;
    regs.M = ms::board_ram();
    ms::system_run(&regs);
}
