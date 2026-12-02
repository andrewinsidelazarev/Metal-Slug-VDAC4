// Список объектов FT812 на ПК (k27): тот же ObjectVideo, что в игре на ESP, по видеопамяти каждого кадра.
// MS_DLSIM=<DAT>: каталоги NGPU/ZCOL/полос из DAT, сцена — ObjectSceneEncoder по VRAM, писателям столбцов и
// палитре платы ПК. Банки всегда «загружены» (адреса RAM_G условные), поэтому считаются только слова и
// прямоугольники списка. Строка «L кадр слов прямоугольников g pt DLC…» — если кадр больше MS_DLSIM_MIN слов
// или не поместился; «S» раз в 600 кадров — наибольший кадр за это время.
#include "object_video.h"
#include "object_assets.h"
#include "zoom_catalog.h"
#include "strip_index.h"
#include "object_scene.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

// ObjectVideo::draw не вызывается: список только строится и считается.
bool mslug::FtCommands::words(const uint32_t*, unsigned) { return false; }
bool mslug::FtCommands::swap(bool) { return false; }

namespace dlsim {
using namespace mslug;
struct Ctx {
    std::vector<uint8_t> dat;
    std::map<uint32_t, uint32_t> sources;
    std::map<std::vector<uint32_t>, uint32_t> palettes;
    uint32_t cursor = 0x40000, pal_cursor = 0;
};
static uint32_t u32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
static bool read_at(void* c, uint32_t at, uint8_t* out, unsigned n) {
    auto& d = static_cast<Ctx*>(c)->dat;
    if (at > d.size() || n > d.size() - at) return false;
    std::memcpy(out, d.data() + at, n);
    return true;
}
static Ctx* ctx = nullptr;
static bool read_fn(uint32_t at, void* out, unsigned n) { return read_at(ctx, at, static_cast<uint8_t*>(out), n); }
static uint32_t crc32(const uint8_t* p, unsigned n) {
    uint32_t c = ~0u;
    for (unsigned i = 0; i < n; ++i) { c ^= p[i]; for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
    return ~c;
}
static void* alloc(void*, unsigned n) { return std::malloc(n); }
static void release(void*, void* p) { std::free(p); }
static void* alloc1(unsigned n) { return std::malloc(n); }
static void release1(void* p) { std::free(p); }
static ObjectReady source(void* c, uint32_t offset, unsigned bytes, uint32_t* ramg) {
    auto& x = *static_cast<Ctx*>(c);
    auto f = x.sources.find(offset);
    if (f != x.sources.end()) { *ramg = f->second; return ObjectReady::ready; }
    x.cursor = (x.cursor + 511) & ~511u;
    if (x.cursor + bytes > 0x2F0000) x.cursor = 0x40000;   // условный RAM_G: адрес по кругу
    *ramg = x.cursor; x.sources[offset] = x.cursor; x.cursor += bytes;
    return ObjectReady::ready;
}
static bool palette(void* c, const uint32_t* colors, unsigned count, uint32_t* ramg) {
    auto& x = *static_cast<Ctx*>(c);
    std::vector<uint32_t> key(colors, colors + count);
    auto f = x.palettes.find(key);
    if (f != x.palettes.end()) { *ramg = f->second; return true; }
    *ramg = x.pal_cursor; x.palettes[key] = x.pal_cursor; x.pal_cursor = (x.pal_cursor + count * 2) % 0x20000;
    return true;
}
struct Sim {
    Ctx c;
    ObjectAssets assets;
    ZoomColumnCatalog columns;
    StripIndex strips;
    ObjectSceneEncoder encoder;
    ObjectScene scene;
    ObjectVideo video;
    const uint8_t* zoom = nullptr;
    unsigned min_words = 1900, max_words = 0, max_frame = 0, max_spans = 0, over = 0;
};
static Sim* sim = nullptr;
static const ZoomColumnCatalog* catalog = nullptr;
static const uint8_t* opacity(void*, uint32_t payload, unsigned stride, unsigned rows) { return catalog->opacity(payload, stride, rows); }

static bool start(const char* path) {
    sim = new Sim();
    ctx = &sim->c;
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END); const long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
    sim->c.dat.resize(size_t(n));
    if (std::fread(sim->c.dat.data(), 1, size_t(n), f) != size_t(n)) return false;
    std::fclose(f);
    const uint8_t* h = sim->c.dat.data();
    auto row = [&](unsigned at, uint32_t& off, uint32_t& bytes) { off = u32(h + at + 16); bytes = u32(h + at + 20); };
    uint32_t zoom_at, zoom_bytes, ngpu_at, ngpu_bytes, zcol_at, zcol_bytes;
    row(64 + 4 * 32, zoom_at, zoom_bytes); row(64 + 9 * 32, ngpu_at, ngpu_bytes); row(1024, zcol_at, zcol_bytes);
    sim->zoom = h + zoom_at;
    VideoIo io{};
    io.context = &sim->c; io.allocate = alloc; io.deallocate = release;
    if (!sim->assets.start({&sim->c, read_at}, io, ngpu_at, ngpu_bytes)) { std::fprintf(stderr, "dlsim: assets %s\n", sim->assets.error()); return false; }
    if (!sim->columns.start({&sim->c, read_at}, io, zcol_at, zcol_bytes)) { std::fprintf(stderr, "dlsim: zcol %s\n", sim->columns.error()); return false; }
    catalog = &sim->columns;
    {   // Самопроверка каталога: каждая строка индекса DAT находится по своему ключу.
        const uint8_t* z = h + zcol_at;
        const unsigned count = u32(z + 8), index_at = u32(z + 24);
        unsigned found = 0;
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t* r = z + index_at + 24 * i;
            const uint32_t key[4] = {u32(r), u32(r + 4), u32(r + 8), u32(r + 12)};
            const auto* e = sim->columns.find(key);
            // Упакованная запись (k30) должна вернуть смещение, байты и флаги строки DAT как есть.
            found += e && e->offset() == u32(r + 16) && e->bytes() == unsigned(r[20] | r[21] << 8) &&
                     e->flags() == unsigned(r[22] | r[23] << 8);
        }
        std::fprintf(stderr, "dlsim: zcol self-check %u of %u rows found\n", found, count);
    }
    if (!sim->strips.load(h, uint32_t(n), read_fn, crc32, alloc1, release1)) { std::fprintf(stderr, "dlsim: strips\n"); return false; }
    if (const char* m = std::getenv("MS_DLSIM_MIN")) sim->min_words = unsigned(std::atoi(m));
    std::fprintf(stderr, "dlsim: %s zcol %u entries, strips %u\n", path, sim->columns.opacity_count(), sim->strips.count());
    return true;
}

// Neo Geo colour → RGBA (как tests/object_video_test.cpp color()).
static uint32_t color(uint16_t w) {
    unsigned dark = w >> 15, r = ((w >> 7) & 30) | ((w >> 14) & 1), g = ((w >> 3) & 30) | ((w >> 13) & 1), b = ((w << 1) & 30) | ((w >> 12) & 1);
    return 0xff000000u | ((((r << 1) | !dark) * 255 / 63) << 16) | ((((g << 1) | !dark) * 255 / 63) << 8) | (((b << 1) | !dark) * 255 / 63);
}

void frame(uint32_t number, const uint16_t* vram, const uint32_t (*origins)[2], const uint16_t* pal, bool bios_font, uint8_t animation) {
    if (!sim) {
        const char* path = std::getenv("MS_DLSIM");
        if (!path || !start(path)) { std::fprintf(stderr, "dlsim: start failed\n"); std::exit(3); }
    }
    static uint32_t writers[381], contexts[381], colors[4096];
    for (unsigned i = 0; i < 381; ++i) { writers[i] = origins[i][0]; contexts[i] = origins[i][1]; }
    for (unsigned i = 0; i < 4096; ++i) colors[i] = color(pal[i]);
    auto& s = *sim;
    if (!s.encoder.capture(s.scene, vram, writers, contexts, colors, bios_font, animation)) {
        std::printf("E %u scene capture failed column %u\n", unsigned(number), s.encoder.error_column());
        return;
    }
    ObjectVideoIo io{&s.c, source, palette};
    io.columns = &s.columns;
    io.opacity = s.columns.opacity_count() ? opacity : nullptr;
    io.strips = &s.strips;
    const auto ready = s.video.prepare(s.scene, s.assets, s.zoom, io, 0x100000);
    const unsigned words = ready == ObjectReady::capacity ? s.video.first_pass_words() : s.video.words();
    const unsigned spans = s.video.spans();
    if (ready == ObjectReady::failed) { std::printf("E %u prepare failed: %s\n", unsigned(number), s.video.error()); return; }
    if (ready == ObjectReady::capacity) ++s.over;
    if (words > s.max_words) { s.max_words = words; s.max_frame = number; s.max_spans = spans; }
    if (ready == ObjectReady::capacity || words >= s.min_words) {
        const unsigned* o = s.video.origins();
        unsigned c[4]; s.video.shapes(c);
        std::printf("L %u w%u sp%u %s g%u pt%u n%u pre%u hud%u cat%u zoom%u full%u pt%u w1%u h1%u big%u\n", unsigned(number), words, spans,
                    ready == ObjectReady::capacity ? (s.video.first_pass_words() ? "OVER" : s.video.error()) : "ok",
                    s.video.progressions(), s.video.points(), o[4], o[5], o[0], o[1], o[2], o[3], c[0], c[1], c[2], c[3]);
    }
    if (number % 600 == 0) {
        std::printf("S %u max w%u sp%u at %u over%u\n", unsigned(number), s.max_words, s.max_spans, s.max_frame, s.over);
        s.max_words = s.max_spans = s.over = 0;
    }
}
}  // namespace dlsim
