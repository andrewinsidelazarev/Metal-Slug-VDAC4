// Ядро среды в приложении: вход по адресу (таблицы и подмены), возвраты,
// прерывание кадра, досрочный возврат задачи. Модули кода зовут это через
// RtApi (ms_rt.h). Один в один с прелюдией build/lift/mslug_code.py.
#include "ms_rt.h"
#include <csetjmp>
#ifdef NG_TARGET
#include "ms_sprite_column.h"
extern "C" void ms_lspc_address_data(uint32_t,uint32_t,uint32_t);
#endif

namespace ms {

extern const TableRef ENTRY_TABLE[];
extern const unsigned ENTRY_COUNT;
extern const TableRef CLEAN_TABLE[];
extern const unsigned CLEAN_COUNT;
struct TryFrame { jmp_buf jb; TryFrame* prev; };
void** ms_funcs;

// ---- подмены системы (вызовы BIOS и т. п.) ----
namespace {
constexpr unsigned MAX_OVR = 32;
Entry ovr[MAX_OVR]; unsigned novr;

// Cache the immutable table pairs (68000 address -> ms_funcs index), not function pointers, since a new
// launch can relocate the native modules. 1024/512 slots: with 64 a boss frame kept missing, and each miss
// was a binary search over ENTRY_TABLE (10859 entries, 87 KB in PSRAM) — 12 % of the logic's D-cache misses.
constexpr unsigned ENTRY_SLOTS=1024,CLEAN_SLOTS=512;
constexpr uint32_t EMPTY_SLOT=0xFFFFFFFFu;   // no 68000 address is odd-aligned this high
TableRef entry_cache[ENTRY_SLOTS];
TableRef clean_cache[CLEAN_SLOTS];
bool caches_ready=false;
void clear_caches(){
    for(auto& e:entry_cache)e={EMPTY_SLOT,0};
    for(auto& e:clean_cache)e={EMPTY_SLOT,0};
    caches_ready=true;
}
unsigned cache_slot(uint32_t address,unsigned slots){return ((address>>1)^(address>>11))&(slots-1);}
const TableRef* lookup(const TableRef* table,unsigned count,uint32_t address) {
    unsigned lo=0,hi=count;
    while(lo<hi){
        const unsigned mid=lo+(hi-lo)/2;
        if(table[mid].addr<address)lo=mid+1;else hi=mid;
    }
    return lo<count&&table[lo].addr==address?table+lo:nullptr;
}
EntryFn find_entry(uint32_t t) {
    if(!caches_ready)clear_caches();
    auto& entry=entry_cache[cache_slot(t,ENTRY_SLOTS)];
    if(entry.addr!=t){
        for(unsigned i=0;i<novr;++i)if(ovr[i].addr==t)return ovr[i].fn;
        const TableRef* found=lookup(ENTRY_TABLE,ENTRY_COUNT,t);
        if(!found)return nullptr;
        entry=*found;
    }
    return reinterpret_cast<EntryFn>(ms_funcs[entry.id]);
}
CleanFn find_clean(uint32_t t) {
    if(!caches_ready)clear_caches();
    auto& entry=clean_cache[cache_slot(t,CLEAN_SLOTS)];
    if(entry.addr!=t){
        const TableRef* found=lookup(CLEAN_TABLE,CLEAN_COUNT,t);
        if(!found)return nullptr;
        entry=*found;
    }
    return reinterpret_cast<CleanFn>(ms_funcs[entry.id]);
}
}  // namespace

void set_override(uint32_t addr, EntryFn fn) {
    if(!caches_ready)clear_caches();
    auto& cached=entry_cache[cache_slot(addr,ENTRY_SLOTS)];
    if(cached.addr==addr)cached={EMPTY_SLOT,0};
    for (unsigned i = 0; i < novr; ++i) if (ovr[i].addr == addr) { ovr[i].fn = fn; return; }
    if (novr < MAX_OVR) ovr[novr++] = {addr, fn};
}

[[noreturn]] void ms_rt_fatal(const char* what, uint32_t value) { board_fatal(what, value); }

[[noreturn]] void ms_rt_yield(Regs* R, uint32_t target) {
    if (!R->try_top) ms_fatal("Yield вне планировщика", target);
    longjmp(R->try_top->jb, int(target & 0xFFFFFFu));
}

uint32_t ms_rt_try_fn(Regs* R, void (*fn)(void*), void* ctx) {
    TryFrame fr; fr.prev = R->try_top; R->try_top = &fr;
    int v = setjmp(fr.jb);
    if (v == 0) { fn(ctx); R->try_top = fr.prev; return NONE; }
    R->try_top = fr.prev;
    return uint32_t(v) & 0xFFFFFFu;
}

#ifdef NG_TARGET
static bool draw_sprite_column(Regs* r,uint32_t address){
    return native_sprite_column(r,address,[r](uint32_t at)->uint32_t{
        if((at&0xf00000u)==0x100000u){
            const uint8_t* p=r->M+(at&0xfffe);
            return (unsigned(p[0])<<8)|p[1];
        }
        return board_r16(at&0xfffffeu);
    },ms_lspc_address_data);
}
#endif
// ---- вызовы по адресу ----
uintptr_t ms_stack_low = UINTPTR_MAX;   // самый глубокий стек при входе по адресу (замер запаса)
uint32_t ms_rt_call(Regs* R, uint32_t t) {
    uintptr_t here = reinterpret_cast<uintptr_t>(&t);
    if (here < ms_stack_low) ms_stack_low = here;
#ifdef NG_TARGET
    if (t-0x05b580u<=0x74 && draw_sprite_column(R,t)) return pop4(R);
#endif
    EntryFn f = find_entry(t);
    if (!f) ms_fatal("вход без перевода", t);
    return f(R, t);
}

uint32_t ms_rt_settle(Regs* R, uint32_t r, uint32_t n, uint32_t sp, const Set* loc) {
    for (;;) {
        if (r & JUMP) {
            if (R->a7 > sp) return r;       // стек снят выше этого кадра: переход сделает тот, чей он
            uint32_t t = r & 0xFFFFFFu;
            if (t == n || (loc && loc->has(t))) return t;
            r = CALL(R, t); continue;
        }
        if (r == n) return r;
        if (R->a7 <= sp) {
            if (loc && loc->has(r)) return r;
            r = CALL(R, r); continue;
        }
        return r;
    }
}

uint32_t ms_rt_jumps(Regs* R, uint32_t r, uint32_t sp) {
    while (r != NONE && (r & JUMP) && R->a7 <= sp) {
#ifdef NG_TARGET
        if ((r&0xffffffu)-0x05b580u<=0x74 && draw_sprite_column(R,r&0xffffffu)) return NONE;
#endif
        CleanFn f = find_clean(r & 0xFFFFFFu);
        if (!f) return r;
        r = f(R);
    }
    return r;
}

uint32_t ms_rt_exception(Regs* R, uint32_t vec, uint32_t ret) {
    uint32_t old = gsr(R);
    set_sr_g(R, (old | 0x2000u) & ~0x8000u);
    uint32_t sp = R->a7;
    push4(R, ret); push2(R, old);
    uint32_t r = CALL(R, rl(R, vec * 4) & 0xFFFFFFu);
    return settle(R, r, ret, sp);
}

uint32_t ms_rt_irq(Regs* R, uint32_t level, uint32_t pc) {
    uint32_t old = gsr(R);
    set_sr_g(R, ((old | 0x2000u) & ~0x8700u) | level << 8);
    uint32_t sp = R->a7;
    push4(R, pc); push2(R, old);
    uint32_t r = CALL(R, rl(R, 0x60 + level * 4) & 0xFFFFFFu);
    if (r != pc) r = settle(R, r, pc, sp);
    return r;
}

uint32_t ms_rt_idle(Regs* R, uint32_t pc) {
    R->T0 = 0;
    board_vblank(R);
    if (R->IPL < 1) return irq(R, 1, pc) & 0xFFFFFFu;
    return pc;
}

uint32_t ms_rt_watchdog(Regs* R, uint32_t pc) {
    board_watchdog(pc);
    return idle(R, pc);
}

void run_from(Regs* R, uint32_t pc) {
    for (;;) pc = CALL(R, pc) & 0xFFFFFFu;
}

const RtApi ms_rt_api = {
    RT_API_VERSION, nullptr, board_r8, board_r16, board_w8, board_w16,
    ms_rt_call, ms_rt_settle, ms_rt_jumps, ms_rt_exception, ms_rt_irq, ms_rt_idle, ms_rt_watchdog,
    ms_rt_yield, ms_rt_fatal, ms_rt_try_fn, board_w16_graphics, board_rom_line,
};

}  // namespace ms
