// SPDX-License-Identifier: MIT
#include "port.h"
#include "core0_idle.h"
#include "core_pmu.h"
#include "object_gpu.h"
#include "demo_bank_plan.h"
#include "transition_banks.h"
#include "hot_prom.h"
#include "prom_hot_pages.h"
#include <cstdio>
#include <cstring>
#include <new>
extern "C" {
#include "ng_internal.h"
#include <neogeorecomp/bus.h>
}
#include "ms_rt.h"
#include "ms_board.h"
#include "ms_imports.h"
#include <csetjmp>
#ifdef MS_PREP_PROF
extern uint32_t ms_prep_prof[40];   // src/object_video.cpp: такты стадий prepare() (сборка для эмулятора)
extern uint32_t ms_frame_prof[8];   // object_gpu.cpp: такты частей ms_object_frame нарастающим итогом
#endif
int64_t ng_frame_start;
uint32_t ms_prof[MS_PROF_COUNT];
namespace {
mslug::PagedRom program;
// Страницы ПЗУ программы, которые читает игра (include/prom_hot_pages.h): LZ4 в PSRAM с загрузки.
mslug::HotProm hot_program;
uint32_t prom_sd_reads,prom_sd_ms;   // промахи, прочитанные с SD (страниц нет в hot_program)
uint32_t frame_clock,program_wait,program_reads;
uint32_t frame_sfx_cycles;
struct TickTiming {unsigned tick,start,elapsed,prom,reads;};
TickTiming transition_ticks[48];
unsigned recorded_ticks=0;
void sample_transition(unsigned tick,unsigned elapsed){
    if(recorded_ticks>=48)return;
    const unsigned mode=ms::board_ram()[0xfdaf];
    if((mode==2 && tick>=800 && tick<=831)||(mode==1 && tick>=10888 && tick<=10901))
        transition_ticks[recorded_ticks++]={tick,frame_clock,elapsed,program_wait,program_reads};
}
mslug::Core0Idle core0_idle;
std::atomic<unsigned> rest_windows{0}, audio_joins{0}, asset_joins{0};
void allow_core0_idle(uint32_t now){
    if(!core0_idle.due(now))return;
    const unsigned peers=core0_idle.pause(*ms_core,now);
    if(peers&mslug::Core0Idle::audio)audio_joins.fetch_add(1,std::memory_order_relaxed);
    if(peers&mslug::Core0Idle::assets)asset_joins.fetch_add(1,std::memory_order_relaxed);
    rest_windows.fetch_add(1,std::memory_order_relaxed);
}

bool program_page(void*,uint32_t at,uint8_t* out,unsigned bytes){
    // Горячая страница — распаковка LZ4 из PSRAM, иначе чтение с SD (~9 мс на плате).
    if(const int hot=hot_program.read(at-ms_sections[MS_PROM].offset,out,bytes)){
        if(hot<0)ms_error("PROM HOT PAGE DAMAGED");
        return hot>0;
    }
    allow_core0_idle(ms_core->millis());
    const auto start=ms_core->millis();
    const bool ok=ms_read(at,out,bytes);
    const uint32_t spent=ms_core->millis()-start;
    program_wait+=spent;++program_reads;prom_sd_ms+=spent;++prom_sd_reads;
    return ok;
}
// ahead: its banks were queued by a lookahead pass; the logic keeps such a snapshot rather than overwrite it.
struct Slot {mslug::ObjectScene* scene;unsigned state;uint32_t serial;mslug::ObjectSceneReuse reuse;uint32_t published_ms;bool ahead;};
unsigned ahead_shown=0,ahead_lost=0; // under plan_mutex: looked-ahead snapshots shown / overwritten
// Display delay: the renderer shows snapshot N when N+1..N+K have arrived (K = 1 or 2 logic frames,
// ~17 ms each), and queues the banks of every snapshot as soon as it arrives. Each frame is shown whole,
// K frames later; the loader gets K frames of lead. K = 2 needs the fourth snapshot slot.
// K = 1: на плате K = 2 проигрывал во всех замерах (поочерёдно по 6 окон в одной игре: k15j 37,3 против 44,7 к/с,
// k17g 44,9 против 47,9, k19 42,4 против 43,2): лишний проход заказа банков стоит ЦП дороже, чем даёт запас.
#ifndef MS_DISPLAY_DELAY
#define MS_DISPLAY_DELAY 1
#endif
// Snapshots are ~95 KB each (PSRAM). Three: the one shown, the next, the one logic writes. The fourth holds
// the second waiting snapshot of the two-frame delay; it is added once play has started, only when PSRAM
// still has a 32 KB reserve after it (add_delay_slot). Otherwise the game runs with three and a one-frame
// delay. In play PSRAM moves by under 2 KB on the board.
constexpr unsigned slot_limit=4;
unsigned slot_count=3;   // under plan_mutex once the game runs
Slot slots[slot_limit]{};

mslug::ObjectSceneEncoder* scene_encoder;
void* plan_mutex;
void* plan_ready; // логика опубликовала снимок: рендер просыпается сразу, без опроса по 1 мс
int reading=-1; // снимок, который сейчас читает renderer; под plan_mutex
uint32_t last_chosen=0; // serial of the snapshot last taken for display (under plan_mutex): older ones are never shown
void add_delay_slot(){
    if(!MS_DISPLAY_DELAY)return;
    void* scene=ms_alloc(sizeof(mslug::ObjectScene));
    void* reserve=scene?ms_alloc(32*1024):nullptr;
    if(reserve)ms_core->free(reserve);
    if(!reserve){
        if(scene)ms_core->free(scene);
        ms_core->log("MS DELAY slots=3 (no PSRAM reserve for a fourth)");
        return;
    }
    ms_core->mutex_lock(plan_mutex);
    slots[3].scene=static_cast<mslug::ObjectScene*>(scene);slots[3].state=0;slots[3].reuse={};
    slot_count=4;
    ms_core->mutex_unlock(plan_mutex);
    ms_core->log("MS DELAY slots=4");
}
#ifdef MS_PREP_PROF
// Долгие кадры: снимки, которые так и не показаны. over — логика затёрла готовый снимок (свободного слота нет);
// nopub — кадр логики без снимка; drop — отрисовка пропустила старый снимок ради более нового;
// repl — снимок, ждавший банков, заменён новым (prefetch_snapshot). Все под plan_mutex.
std::atomic<unsigned> lost_over{0},lost_nopub{0},lost_drop{0},lost_repl{0};
#define LOST(name) name.fetch_add(1,std::memory_order_relaxed)
unsigned lost_all(){return lost_over.load(std::memory_order_relaxed)+lost_nopub.load(std::memory_order_relaxed)+
                           lost_drop.load(std::memory_order_relaxed)+lost_repl.load(std::memory_order_relaxed);}
#else
#define LOST(name) ((void)0)
#endif
void snapshot_done(){ms_core->mutex_lock(plan_mutex);if(reading>=0){slots[reading].state=0;reading=-1;}ms_core->mutex_unlock(plan_mutex);}
std::atomic<bool> logic_done{true},boot_ready{false},first_consumed{false},first_presented{false};
std::atomic<bool> logic_ready{false};
void* logic_start;
std::atomic<unsigned> boot_frames{0};
std::atomic<unsigned> logic_ms_sum{0},logic_ms_max{0};
uint32_t serial;
uint8_t *bios,*zoom;
uint8_t* bios_data=nullptr;
uint16_t bios_sectors[512]{};
void compact_bios(){
    uint8_t blank[256];
    std::memset(blank,255,sizeof blank);
    unsigned used=0;
    for(unsigned i=0;i<512;++i){
        bios_sectors[i]=!std::memcmp(bios+i*256,blank,256)?UINT16_MAX:uint16_t(used++);
    }
    if(!used||used==512)return;
    auto* compact=static_cast<uint8_t*>(ms_alloc(used*256));
    if(!compact)return;
    for(unsigned i=0;i<512;++i)if(bios_sectors[i]!=UINT16_MAX)
        std::memcpy(compact+unsigned(bios_sectors[i])*256,bios+i*256,256);
    ms_core->free(bios);bios=nullptr;bios_data=compact;
}
bool pending_start;
unsigned start_sequence;
DemoBankTrigger demo_bank_trigger;
AttractReturn attract_return;
SceneEntry scene_entry;
uint32_t crc32(const uint8_t* data,unsigned bytes) {
    uint32_t crc=~0u;
    for(unsigned i=0;i<bytes;++i) {crc^=data[i];for(unsigned j=0;j<8;++j) crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));}
    return ~crc;
}
uint8_t* resident(unsigned index) {
    const auto& section=ms_sections[index];
    auto* data=static_cast<uint8_t*>(ms_alloc(section.bytes));
    if(!data || !ms_read(section.offset,data,section.bytes)) {ms_error("RESIDENT RESOURCE READ/MEMORY");return nullptr;}
    if(crc32(data,section.bytes)!=section.crc) {ms_error("RESIDENT RESOURCE CRC");return nullptr;}
    return data;
}
int acquire() {
    ms_core->mutex_lock(plan_mutex);
    int slot=-1;
    for(unsigned i=0;i<slot_count;++i) if(slots[i].state==0) {slot=int(i);break;}
    // Preserve the newest complete snapshot while another is waiting for DMA. A snapshot whose
    // banks the lookahead has queued is shown next: when the renderer runs slower than the logic,
    // overwriting it wasted that lead, so the oldest snapshot without queued banks goes first.
    if(slot<0){
        unsigned queued=0;int oldest=-1;
        for(unsigned i=0;i<slot_count;++i){
            if(slots[i].state!=2)continue;
            ++queued;
            if(oldest<0||int32_t(slots[i].serial-slots[oldest].serial)<0)oldest=int(i);
            if(!slots[i].ahead&&(slot<0||int32_t(slots[i].serial-slots[slot].serial)<0))slot=int(i);
        }
        if(slot<0)slot=oldest;
        if(queued<2)slot=-1;
        if(slot>=0&&slots[slot].ahead)++ahead_lost;
        if(first_presented.load(std::memory_order_relaxed)){if(slot>=0)LOST(lost_over);else LOST(lost_nopub);}
    }
    if(slot>=0){slots[slot].state=1;slots[slot].ahead=false;}
    ms_core->mutex_unlock(plan_mutex);return slot;
}
void publish(int slot) {
    if(slot<0) return;
    ms_core->mutex_lock(plan_mutex);slots[slot].serial=++serial;slots[slot].state=2;slots[slot].published_ms=ms_core->millis();ms_core->mutex_unlock(plan_mutex);
    ms_core->signal_give(plan_ready);
}
void release(int slot) {
    if(slot<0) return;
    ms_core->mutex_lock(plan_mutex);slots[slot].state=0;ms_core->mutex_unlock(plan_mutex);
}
bool prefetch_snapshot(){
    ms_core->mutex_lock(plan_mutex);
    if(reading<0){ms_core->mutex_unlock(plan_mutex);return false;}
    int ahead=-1;
    for(unsigned i=0;i<slot_count;++i)
        if(slots[i].state==2&&(ahead<0||int32_t(slots[i].serial-slots[ahead].serial)>0))ahead=int(i);
    if(ahead>=0)slots[ahead].state=4; // Pin while the renderer inspects its dependencies.
    ms_core->mutex_unlock(plan_mutex);
    if(ahead<0)return false;
    bool ready=ms_object_prefetch_next(*slots[ahead].scene);
    ms_core->mutex_lock(plan_mutex);
    if(ready){slots[reading].state=0;slots[ahead].state=3;reading=ahead;last_chosen=slots[ahead].serial;LOST(lost_repl);}
    else{slots[ahead].state=2;slots[ahead].ahead=true;}
    ms_core->mutex_unlock(plan_mutex);
    return ready;
}
bool lit(const mslug::ObjectScene* scene){
    for(unsigned i=0;i<scene->count;++i){const auto& sprite=scene->sprites[i];if(sprite.x>=312||sprite.x+sprite.zoom_x+1<=8)continue;
        for(unsigned p=0;p<sprite.palette_count;++p)for(unsigned pen=1;pen<16;++pen){uint32_t c=scene->colors[sprite.palettes[p]*16+pen];
            if(((c>>16)&255)>=64||((c>>8)&255)>=64||(c&255)>=64)return true;}}
    return false;
}

// ---- логика: код игры на C++ (модули MSCODE0..3), кадр — в ожидании кадра ----
// Xtensa RTOS high-water mark: 4592 bytes used in the previous 24-KiB task.
// Keep >11 KiB headroom and fit the device's observed 23552-byte largest hole.
constexpr unsigned LOGIC_STACK=16384;
jmp_buf logic_exit;                   // выход из кода игры: остановка или ошибка
int slot=-1;                          // снимок, в который пишется текущий кадр
uint32_t next_ms,last_sleep,fraction,frame_began;

// Счётчики производительности CPU0 (Xtensa LX7: два на ядро, регистры ERI),
// на них видно, сколько логика ждёт кэш. Логика закреплена за CPU0. Счёт —
// только на уровне задач (TRACELEVEL 0, KRNLCNT 0), прерывания не попадают.
// Пара событий меняется каждые 300 кадров логики. «clean» — кадры без чтения
// PROM: пока логика ждёт страницу, на CPU0 работают другие задачи.
namespace pmu {
using namespace core_pmu;
unsigned pair=0,frames=0,clean=0;bool on=false;
uint32_t a0,b0,c0;
uint64_t sum_a,sum_b,sum_c,clean_a,clean_b,clean_c;
void program(){core_pmu::program(pair);}
void begin(){if(!on){program();on=true;}a0=rer(pm0);b0=rer(pm0+4);c0=ms_cycles();}
void end(unsigned prom_reads){
    if(!on)return;
    const uint32_t a=rer(pm0)-a0,b=rer(pm0+4)-b0,c=ms_cycles()-c0;
    sum_a+=a;sum_b+=b;sum_c+=c;++frames;
    if(!prom_reads){clean_a+=a;clean_b+=b;clean_c+=c;++clean;}
    if(frames<300)return;
    const unsigned n=clean?clean:1;
    const char* x=pairs[pair].a;const char* y=pairs[pair].b;
    // Тысячи на кадр логики; al — состояние подкачки кэша, re — сколько раз
    // за окно её бит пришлось ставить заново.
    if(ms_log_verbose.load(std::memory_order_relaxed))ms_core->log("MS PMU clean %u/%u: %s=%u %s=%u cyc=%u; all: %s=%u %s=%u cyc=%u",
                 clean,frames,x,unsigned(clean_a/n/1000),y,unsigned(clean_b/n/1000),
                 unsigned(clean_c/n/1000),x,unsigned(sum_a/frames/1000),y,unsigned(sum_b/frames/1000),
                 unsigned(sum_c/frames/1000));
    frames=clean=0;sum_a=sum_b=sum_c=clean_a=clean_b=clean_c=0;
    pair=(pair+1)%pair_count;program();
}
}

void begin_frame() {
    allow_core0_idle(ms_core->millis());
    slot=acquire();
    frame_began=ms_cycles();frame_clock=ms_core->millis();program_wait=program_reads=0;
    frame_sfx_cycles=ms_mixed_sfx_cycles.load(std::memory_order_relaxed);
    pmu::begin();
}

// Конец кадра (board_vblank): картинка в снимок, звук, ввод, темп 59,185 Гц.
void end_frame() {
    if(!ms_running.load()) longjmp(logic_exit,1);
    pmu::end(program_reads);
    const unsigned native_ms=ms_core->millis()-frame_clock;
    const unsigned trace_tick=ms_frames.load(std::memory_order_relaxed);
    if ((trace_tick>=800 && trace_tick<=831)||(trace_tick>=10888 && trace_tick<=10901)) sample_transition(trace_tick,native_ms);
    if(native_ms>=90&&first_presented.load(std::memory_order_relaxed)){
        const unsigned wall_cycles=ms_cycles()-frame_began;
        const unsigned effects=ms_mixed_sfx_cycles.load(std::memory_order_relaxed)-frame_sfx_cycles;
        ms_core->log("MS SLOW TICK logic=%u beganMs=%u nativeMs=%u promMs=%u promReads=%u",ms_frames.load(),frame_clock,native_ms,program_wait,program_reads);
        ms_core->log("MS TICK PROFILE logic=%u wallCycles=%u sfxCompletedCycles=%u",trace_tick,wall_cycles,effects);
    }
    {   // Положение в уровне для плана подкачки: режим BIOS (0x10FDAF), миссия (0x106ECF, по ней игра выбирает
        // музыку), X камеры (0x106F50, целая часть).
        const auto* w=ms::board_ram();
        const uint32_t position=uint32_t(w[0xfdaf]&3)<<30|uint32_t(w[0x6ecf]&7)<<27|(unsigned(w[0x6f50])<<8|w[0x6f51]);
        ms_level_position.store(position,std::memory_order_relaxed);
#if MS_LEVEL_RECORD
        // Раз в 30 тактов — байты WRAM около камеры: искать в записи Y камеры и номер участка уровня.
        if(trace_tick%30==0){
            char hex[2*48+1];
            for(unsigned i=0;i<48;++i)std::snprintf(hex+2*i,3,"%02X",w[0x6f40+i]);
            ms_core->log("MS LP t=%u p=%08X %s",trace_tick,unsigned(position),hex);
        }
#endif
    }
    if(ms_transition_banks.demo_count){
        const auto* w=ms::board_ram();
        const unsigned timer=(unsigned(w[0x0fa2])<<8)|w[0x0fa3];
        const unsigned next_timer=(unsigned(w[0x0fa4])<<8)|w[0x0fa5];
        const uint32_t tick=ms_frames.load(std::memory_order_relaxed);
        const uint32_t cue=attract_return.observe(w[0xfdaf],timer,next_timer,tick);
        if(ms_transition_banks.route_count){
            const uint32_t entry=scene_entry.observe(w,timer,next_timer,cue,tick,ms_transition_banks.scroll);
            if(entry!=ms_scene_entry.load(std::memory_order_relaxed))ms_scene_entry.store(entry,std::memory_order_release);
        }
        if(cue!=ms_attract_return.load(std::memory_order_relaxed))
            ms_attract_return.store(cue,std::memory_order_release);
    }
    if(ms_demo_bank_plan.count){
        const auto tick=ms_frames.load(std::memory_order_relaxed);
        const auto* wram=ms::board_ram();
        const uint32_t cue=demo_bank_trigger.observe(ms_demo_bank_plan,wram,tick);
        if(cue!=ms_demo_bank_cue.load(std::memory_order_relaxed)){
            ms_demo_bank_cue.store(cue,std::memory_order_release);
            if(cue)ms_core->log("MS DEMO CUE tick=%u romFrame=%u scroll=%u",cue,unsigned(ms::frame),
                                unsigned(wram[0x6f50])<<8|unsigned(wram[0x6f51]));
        }
    }
    if(slot>=0) {
        uint32_t v=ms_cycles();
        // ROM boot remains hidden by the loader. Capture logical sources once
        // per frame; the device does not build a raster/strip plan.
        if(!boot_ready.load(std::memory_order_relaxed)&&ms::frame<MS_BOOT_FRAMES){release(slot);slot=-1;}
        else if(!scene_encoder->capture(*slots[slot].scene,lspc_vram,ms_plan_writers(),ms_plan_contexts(),
                 ms_video_object_colors(),ms_video_object_bios()!=0,lspc_anim_counter,ms_plan_source_serials(),
                 &slots[slot].reuse,ms_video_palette_versions())){
            ms_error("OBJECT SCENE UNKNOWN WRITER");longjmp(logic_exit,1);
        }
        ms_prof[MS_PROF_VIDEO]+=ms_cycles()-v;
    }
    ms_prof[MS_PROF_EXEC]+=ms_cycles()-frame_began;
    if(!boot_ready.load(std::memory_order_relaxed)) {
        boot_frames.store(ms::frame);
        if(slot>=0&&lit(slots[slot].scene)) {
            publish(slot);boot_ready.store(true,std::memory_order_release);
            ms_core->log("MS BOOT frames=%u",unsigned(ms::frame));
            // Рендер может отклонить ранний пустой снимок, сохранив загрузчик.
            // После разбора разрешаем логике подготовить следующий снимок;
            // звук включается отдельно, после настоящего показа картинки.
            while(ms_running.load()&&!first_consumed.load(std::memory_order_acquire)) ms_core->delay(1);
            next_ms=last_sleep=ms_core->millis();fraction=0;
        } else release(slot);
    } else publish(slot);
    slot=-1;
    uint32_t a=ms_cycles();audio_sync();ms_prof[MS_PROF_AUDIO]+=ms_cycles()-a;
    ++ms_frames;
    unsigned spent=ms_core->millis()-next_ms;
    if(boot_ready.load(std::memory_order_relaxed)) {
        logic_ms_sum.fetch_add(spent<1000?spent:0,std::memory_order_relaxed);
        if(spent<1000&&spent>logic_ms_max.load(std::memory_order_relaxed))logic_ms_max.store(spent,std::memory_order_relaxed);
        next_ms+=16;fraction+=896;if(fraction>=1000) {++next_ms;fraction-=1000;}
        uint32_t now=ms_core->millis();
        if(int32_t(now-next_ms)>250) {next_ms=now;fraction=0;}
        // Нативные команды звука уже опубликованы; пауза оставляет CPU0 декодеру FLAC и I/O.
        bool slept=false;
        while(ms_running.load()&&int32_t(ms_core->millis()-next_ms)<0) {ms_core->delay(1);slept=true;}
        uint32_t after=ms_core->millis();
        if(slept) last_sleep=after;
        else if(after-last_sleep>=20) {ms_core->delay(1);last_sleep=ms_core->millis();}
    } else {
        // Пока нет первого кадра — без темпа, но ядро уступаем раз в 50 мс.
        if(ms_core->millis()-last_sleep>=20){ms_core->delay(1);last_sleep=ms_core->millis();}
        next_ms=ms_core->millis();
    }
    ms_prof[MS_PROF_FRAME]+=ms_cycles()-frame_began;
    // Ввод: стрелки, Z/Space/Enter — огонь и старт, X — прыжок, C — граната,
    // Esc — главное меню, F12 — выход.
    const uint8_t* ram=bus_wram();bool playing=ram[0xfdaf]==2&&ram[0xfdb6]==1;
    auto buttons=ms_input(playing);
    if(buttons.exit_pressed) {ms_running.store(false);longjmp(logic_exit,1);}
    ms::Inputs in{};in.p1=buttons.player;ms::inputs=in;
    ng_input_t io{};io.p1=buttons.player;io_set_inputs(&io);
    begin_frame();
    if(buttons.pause_pressed) ms::system_to_menu();
}

[[noreturn]] void fatal_stop(const char* what,uint32_t value) {
    char error[64];std::snprintf(error,sizeof error,"CODE %s %06X",what,unsigned(value));
    ms_error(error);ms_running.store(false);longjmp(logic_exit,1);
}

uintptr_t stack_top;                  // стек задачи логики у входа: от него считается глубина
void logic(void*) {
    while(ms_running.load(std::memory_order_acquire)&&!logic_ready.load(std::memory_order_acquire))
        ms_core->signal_wait(logic_start,10);
    if(!ms_running.load(std::memory_order_acquire)) {
        logic_done.store(true,std::memory_order_release);
        return;
    }
    volatile uint32_t mark=0;stack_top=reinterpret_cast<uintptr_t>(&mark);
    static ms::Regs regs;
    regs=ms::Regs{};regs.S=1;regs.IPL=7;regs.M=bus_wram();regs.rom=rom_lines_for_logic();
    ms::on_frame=end_frame;
    next_ms=last_sleep=ms_core->millis();fraction=0;
    core0_idle.reset(next_ms);
    recorded_ticks=0;
    if(!setjmp(logic_exit)) {begin_frame();ms::system_run(&regs);}
    for(unsigned i=0;i<recorded_ticks;++i){
        const auto& t=transition_ticks[i];
        ms_core->log("MS NATIVE TIMING logic=%u beganMs=%u nativeMs=%u promMs=%u promReads=%u",t.tick,t.start,t.elapsed,t.prom,t.reads);
    }
    if(slot>=0) {release(slot);slot=-1;}
    logic_done.store(true,std::memory_order_release);
}
}
void ms_core0_rest_audio(){core0_idle.join(*ms_core,mslug::Core0Idle::audio);}
void ms_core0_rest_assets(){core0_idle.join(*ms_core,mslug::Core0Idle::assets);}
int ms_logic_prepare() {
    logic_done.store(true,std::memory_order_relaxed);
    logic_ready.store(false,std::memory_order_relaxed);
    logic_start=ms_core->signal_create();
    if(!logic_start) {ms_error("LOGIC START SIGNAL");return ZM_NO_MEMORY;}
    logic_done.store(false,std::memory_order_relaxed);
    // All module loads have finished. Logic reads game data through the Evo
    // worker and never opens ESP flash. Keep the native call depth on either heap.
    // PROM page misses read the DAT (ms_read): from the USB drive data_read runs on this stack, +8 KiB for it.
    const int made=ms_core->task_start(logic,nullptr,(ms_usb_active()?LOGIC_STACK+8192:LOGIC_STACK)|ZM_TASK_STACK_PSRAM,3,0);
    if(made!=ZM_OK) {
        logic_done.store(true,std::memory_order_release);
        char error[64];std::snprintf(error,sizeof error,"LOGIC TASK %d STACK %u",made,unsigned(LOGIC_STACK));
        ms_error(error);
        return made;
    }
    ms_core->log("MS LOGIC reserved stack=%u bytes",LOGIC_STACK);
    return ZM_OK;
}
// ОЗУ 68000 (64 КБ, массив в .bss модуля игры) и кэш строк ПЗУ (ms_rt.h: RomLine, 4 КБ) — в PSRAM.
// Внутреннего ОЗУ на плате (прошивка 0.1.159) после куска code_ram под MSCODE4 остаётся ~20 КБ, и всю
// игру прошивке нужно не меньше 12 КБ (Wi-Fi, обмен с Evo, DMA): игра его больше ничем не занимает.
namespace {
ms::RomLine rom_table[ms::ROM_LINES];
}
void ms_wram_reserve() {
    ms_core->log("MS WRAM 64 KB and ROMLINE %u lines in PSRAM %p %p",ms::ROM_LINES,static_cast<void*>(bus_wram()),
                 static_cast<void*>(rom_table));
    ms::board_rom_lines(rom_table);
}
void ms_wram_release() {ms::board_rom_lines(nullptr);}
// 8 байтов ПЗУ программы с index, если они уже в памяти (board.cpp: кэш строк ПЗУ)
const uint8_t* ms_prom_line(uint32_t index) {return program.line8(index);}
void ms_prom_touch(const uint8_t* line) {program.touch(line);}
ms::RomLine* rom_lines_for_logic() {
    ms::board_rom_lines(rom_table);
    return rom_table;
}
void ms_logic_join() {
    if(logic_done.load(std::memory_order_acquire))return;
    ms_core->signal_give(logic_start);
    while(!logic_done.load(std::memory_order_acquire))ms_core->delay(1);
}
namespace ms {
extern uintptr_t ms_stack_low;
[[noreturn]] void board_fatal(const char* what,uint32_t value) {fatal_stop(what,value);}
}
extern "C" void ms_prom_attach(uint8_t*,size_t) {}
extern "C" uint8_t ms_bios_read8(uint32_t address){
    address&=0x1ffff;
    if(bios)return bios[address];
    const unsigned sector=bios_sectors[address>>8];
    return sector==UINT16_MAX?255:bios_data[sector*256+(address&255)];
}
bool ms_rom_blank(uint32_t index); // board.cpp: строки ПЗУ, закрытые системой
extern "C" uint8_t ms_prom_read8(uint32_t index) {
    uint8_t byte=program.read8(index);
    if(program.failed()) ms_error("PROGRAM ROM READ");
    return ms_rom_blank(index)?uint8_t(' '):byte;
}
extern "C" uint16_t ms_prom_read16(uint32_t index){
    uint16_t value=program.read16(index);if(program.failed())ms_error("PROGRAM ROM READ");
    if(ms_rom_blank(index))value=uint16_t((value&0x00FF)|(' '<<8));
    if(ms_rom_blank(index+1))value=uint16_t((value&0xFF00)|' ');
    return value;
}
void ms_render_wake(){if(plan_ready)ms_core->signal_give(plan_ready);}
bool ms_game() {
    attract_return={};scene_entry={};
    boot_ready=false;first_consumed=false;first_presented=false;boot_frames=0;serial=0;pending_start=false;start_sequence=0;
    demo_bank_trigger=DemoBankTrigger{};
    plan_mutex=ms_core->mutex_create();plan_ready=ms_core->signal_create();if(!plan_mutex||!plan_ready) {ms_error("PLAN MUTEX");return false;}
    reading=-1;last_chosen=0;ms_snapshot_done=snapshot_done;
    {
        void* memory=ms_alloc(sizeof(mslug::ObjectSceneEncoder));if(!memory){ms_error("OBJECT ENCODER MEMORY");return false;}
        scene_encoder=new(memory) mslug::ObjectSceneEncoder();
    }
    slot_count=3;slots[3]={};
    for(unsigned i=0;i<slot_count;++i){auto& slot=slots[i];slot.state=0;
        slot.reuse={};
        slot.scene=static_cast<mslug::ObjectScene*>(ms_alloc(sizeof(mslug::ObjectScene)));
        if(!slot.scene){ms_error("VIDEO SNAPSHOT MEMORY");return false;}
    }
    // Sparse native table reads touch many distinct sectors in a single scene.
    // Страницы кэша ПЗУ по 512 байт: игра читает таблицы вразброс, и в модели кэшей на ПК
    // (cpp/host/board.cpp, MS_PROM_SIM) 128 КБ таких страниц дают в 4 раза меньше промахов, чем 128 КБ
    // страниц по 2 КБ. Промах по горячей странице — распаковка LZ4 из PSRAM (hot_program), поэтому
    // кэш мал: 128 КБ (было 512 КБ страниц с SD); сами горячие страницы (~560 КБ LZ4) — ниже.
    const unsigned page_shift=9;
    const unsigned dat_cache_pages=(128u*1024u)>>page_shift;
    const unsigned cache_bytes=dat_cache_pages<<page_shift;
    struct ProgramLifetime {
        uint8_t* cache;
        ~ProgramLifetime(){hot_program.close();if(cache)ms_core->free(cache);}
    } rom{static_cast<uint8_t*>(ms_alloc(cache_bytes+ms_pinned_prom.bytes))};
    if(!rom.cache) {ms_error("ROM CACHE MEMORY");return false;}
    prom_sd_reads=prom_sd_ms=0;
    {
        if(!ms_loading(MS_LOAD_LINKED,"LOADING PROGRAM ROM"))return false;
        const auto start=ms_core->millis();
        const mslug::AssetReader dat{nullptr,[](void*,uint32_t at,uint8_t* out,unsigned bytes){return ms_read(at,out,bytes);}};
        if(!hot_program.open(dat,ms_sections[MS_PROM].offset,ms_prom_hot_bitmap,ms_alloc,ms_core->free)||
           hot_program.pages()!=MS_PROM_HOT_PAGES){ms_error("PROM HOT PAGES LOAD");return false;}
        ms_core->log("MS PROM hot pages=%u lz4Bytes=%u loadMs=%u",hot_program.pages(),hot_program.resident_bytes(),
                     unsigned(ms_core->millis()-start));
    }
    mslug::AssetReader reader{nullptr,program_page};
    if(!program.start(rom.cache,dat_cache_pages,ms_sections[MS_PROM].offset,ms_sections[MS_PROM].bytes,reader,page_shift)) {
        ms_error("ROM CACHE FORMAT");return false;
    }
    program.on_evict([]{ms::board_rom_flush();});   // строки кэша ПЗУ указывали в вытесненную страницу
    ms::board_rom_flush();
    if(ms_pinned_prom.bytes){
        uint8_t* pinned=rom.cache+cache_bytes;
        if(!ms_loading(MS_LOAD_LINKED,"LOADING GAME TABLES")||
           !ms_read(ms_pinned_prom.offset,pinned,ms_pinned_prom.bytes)||
           crc32(pinned,ms_pinned_prom.bytes)!=ms_pinned_prom.crc||
           !program.pin_lines(pinned,ms_pinned_prom.bytes)){ms_error("PINNED PROM LOAD");return false;}
    }
    // Полоса движется по прочитанным байтам постоянных разделов: на плате их
    // чтение — около 5 секунд, столько же весит этот отрезок полосы.
    const unsigned resident_total=ms_sections[MS_BIOS].bytes+ms_sections[MS_ZOOM].bytes+ms_sections[MS_M1].bytes;
    unsigned resident_done=0;
    auto resident_step=[&](unsigned index,const char* caption) {
        bool shown=ms_loading(MS_LOAD_LINKED+(MS_LOAD_SECTIONS_END-MS_LOAD_LINKED)*resident_done/resident_total,caption);
        resident_done+=ms_sections[index].bytes;return shown;
    };
    if(!resident_step(MS_BIOS,"LOADING BIOS"))return false;
    bios=resident(MS_BIOS);if(!bios)return false;
    struct BiosLifetime {
        ~BiosLifetime(){if(bios)ms_core->free(bios);if(bios_data)ms_core->free(bios_data);bios=bios_data=nullptr;}
    } bios_lifetime;
    if(ms_resident_sfx_bytes||ms_hq_texture_at)compact_bios();
    if(!resident_step(MS_ZOOM,"LOADING ZOOM TABLE"))return false;
    zoom=resident(MS_ZOOM);if(!zoom)return false;
    if(!resident_step(MS_M1,"LOADING SOUND ROM"))return false;
    auto* m1=resident(MS_M1);if(!m1)return false;
    audio_init(m1,ms_sections[MS_M1].bytes,nullptr,nullptr,nullptr,0);
    ms_core->free(m1);
    ng_cycles=ng_frame_start=0;
    ng_board_t board{nullptr,0x200000,bios,1};bus_init(&board);io_reset(1);
    if(video_load(nullptr,0x1000000,nullptr,0x20000,nullptr,zoom)!=0){ms_error("VIDEO STATE INIT");return false;}
    ms_core->free(zoom);zoom=nullptr; // video_load has copied the 64 KiB zoom LUT
    struct SoundLifetime {~SoundLifetime() {ms_audio_close();audio_shutdown();}} sound_lifetime;
    ng_cycles=ng_frame_start=0;bus_reset();lspc_reset();pal_select_bank(0);video_set_fix_bios(1);
    audio_select_bios_rom(1);audio_reset();ng_irq_pending=0;ms::board_init();
    if(!ms_loading(MS_LOAD_SECTIONS_END,"LOADING AUDIO INDEX")||!ms_audio_open())return false;
    if(!ms_gpu_open()) {ms_error("FT812 MODE");return false;}
    if(ms_section_count>MS_PROMZ)ms_audio_prepare_effects();
    ms_core->log("MS PROM source=DAT cacheBytes=%u pages=%u pinnedBytes=%u hotPages=%u hotBytes=%u",cache_bytes,dat_cache_pages,
                 ms_pinned_prom.bytes,hot_program.pages(),hot_program.resident_bytes());
    if(!ms_running.load(std::memory_order_acquire))return false;
    logic_ready.store(true,std::memory_order_release);
    ms_core->signal_give(logic_start);
    ms_core->log("MS LOGIC active stack=%u bytes",LOGIC_STACK);
    uint32_t last=0,changed=ms_core->millis(),previous=ms_frames.load();
    while(ms_running.load()&&!boot_ready.load(std::memory_order_acquire)) {
        uint32_t now=ms_core->millis();
        unsigned frames=ms_frames.load();
        if(frames!=previous) {previous=frames;changed=now;}
        if(uint32_t(now-changed)>15000) {
            char error[64];std::snprintf(error,sizeof error,"BOOT STALL F%u",frames);ms_error(error);break;
        }
        if(now-last>=100) {
            char caption[32];std::snprintf(caption,sizeof caption,"GAME %04u",frames);
            // Запуск ПЗУ без ввода детерминирован: число его кадров известно
            // (MS_BOOT_FRAMES), поэтому доля пройденных кадров — настоящий прогресс.
            unsigned booted=boot_frames.load();if(booted>MS_BOOT_FRAMES)booted=MS_BOOT_FRAMES;
            last=now;if(!ms_loading(MS_LOAD_BOOT+(MS_LOAD_GRAPHICS-MS_LOAD_BOOT)*booted/MS_BOOT_FRAMES,caption)) {ms_error("BOOT PROGRESS");break;}
        }
        ms_core->delay(1);
    }
    uint32_t shown=0,window=ms_core->millis(),rendered=0,logic_start=ms_frames.load();
    unsigned upload_bytes=0,copy_bytes=0,texture_hits=0;
    unsigned tx_start=0,calls_start=0,reads_start=0,bytes_start=0,objects=0,unused=0;
    unsigned render_cpu=0,render_sum=0,render_max=0,draw_sum=0,miss_sum=0,palette_sum=0,words_max=0;
    unsigned pending_attempts=0,capacity_skips=0,max_output_gap=0,ready_replacements=0;
    uint32_t last_output=window;
    uint32_t last_prefetch=window;
    unsigned program_sum=0,universal_sum=0,hud_sum=0,lookup_hits=0,lookup_searches=0;
    auto io_previous=ms_file.statistics();
    ms_gpu_work(tx_start,calls_start,reads_start,bytes_start,unused);
    uint32_t last_sleep=ms_core->millis();
    unsigned wnd=0,idle_ms=0,thrash_frames=0;uint32_t lookahead_cyc=0;unsigned delay=MS_DISPLAY_DELAY;
    uint32_t tick[6]{};
    {   // Сколько на этой прошивке длятся delay(1) и ожидания сигнала (тик FreeRTOS), тысячи тактов. Сигнал для
        // пробы больше не создаётся: их у приложения 16 на всё (ModuleApp::kMaxSync), а удалить нельзя; ожидания
        // сигнала давно измерены (k9: тик 1 мс), осталась только delay(1).
        void* probe=nullptr;const uint32_t m0=ms_core->millis(),c0=ms_cycles();
        ms_core->delay(1);const uint32_t c1=ms_cycles();
        if(probe)ms_core->signal_wait(probe,1);
        const uint32_t c2=ms_cycles();
        if(probe)ms_core->signal_wait(probe,5);
        const uint32_t c3=ms_cycles();
        if(probe)ms_core->signal_wait(probe,10);
        const uint32_t c4=ms_cycles();
        tick[0]=(c1-c0)/1000;tick[1]=(c2-c1)/1000;tick[2]=(c3-c2)/1000;tick[3]=(c4-c3)/1000;tick[4]=(c4-c0)/1000;tick[5]=ms_core->millis()-m0;
        ms_core->log("MS TICK Kcyc delay1=%u wait1=%u wait5=%u wait10=%u total=%u ms=%u",tick[0],tick[1],tick[2],tick[3],tick[4],tick[5]);
    }
#ifdef MS_PREP_PROF
    // Долгие кадры: цикл отрисовки — от конца одного снимка (показан или пропущен по ёмкости) до конца
    // следующего; его такты по частям. Цикл с потерей — тот, за время которого хоть один снимок не показан.
    // LC_RG — ожидание замка RAM_G, уже вошедшее в LC_HUD или LC_PAL (в сумму не входит).
    enum {LC_IDLE,LC_YIELD,LC_AHEAD,LC_PRE,LC_PREP,LC_SWAP,LC_CMD,LC_HUD,LC_PAL,LC_DL,LC_PRED,LC_BANK,LC_PF,LC_LOG,LC_REST,LC_RG,LC_COUNT};
    struct LongCycle {uint32_t part[LC_COUNT],total;unsigned lost;};
    LongCycle lc{},lw_worst[3]{};
    uint32_t lc_began=ms_cycles(),fp_before[8];unsigned lc_lost=lost_all();
    uint64_t lw_sum[2][LC_COUNT]{};unsigned lw_n[2]{},lw_hist[2][5]{};
    unsigned lw_base[4]{lost_over.load(),lost_nopub.load(),lost_drop.load(),lost_repl.load()};
    auto lc_end=[&](){
        lc.total=ms_cycles()-lc_began;lc_began+=lc.total;
        uint32_t known=0;for(unsigned i=0;i<LC_REST;++i)known+=lc.part[i];
        lc.part[LC_REST]=lc.total>known?lc.total-known:0;
        const unsigned all=lost_all();lc.lost=all-lc_lost;lc_lost=all;
        const unsigned k=lc.lost?1:0;++lw_n[k];
        for(unsigned i=0;i<LC_COUNT;++i)lw_sum[k][i]+=lc.part[i];
        // Кадр логики 16,9 мс = 4055 тысяч тактов при 240 МГц: <1, <1,5, <2, <3 и от 3 кадров логики.
        const uint32_t f=4055000;
        ++lw_hist[k][lc.total<f?0:lc.total<f*3/2?1:lc.total<2*f?2:lc.total<3*f?3:4];
        unsigned at=3;while(at&&lw_worst[at-1].total<lc.total)--at;
        if(at<3){for(unsigned j=2;j>at;--j)lw_worst[j]=lw_worst[j-1];lw_worst[at]=lc;}
        lc=LongCycle{};
    };
#define LC_TIME(slot,...) do{const uint32_t lc_t=ms_cycles();__VA_ARGS__;lc.part[slot]+=ms_cycles()-lc_t;}while(0)
#else
#define LC_TIME(slot,...) do{__VA_ARGS__;}while(0)
#endif
    while(ms_running.load()) {
        // Under RAM_G thrash (mission 1 boss) the successor's banks evict the current frame's own:
        // show the newest snapshot and queue nothing ahead until the reloads stop.
        const bool thrash=ms_object_thrashing();
        ms_core->mutex_lock(plan_mutex);
        int chosen=reading,next=-1;
        const bool retry=chosen>=0;
        if(!retry){
            // Complete snapshots, newest first. One older than the last shown (a held frame was replaced
            // by a newer ready one) is dropped: the picture never steps back.
            int order[slot_limit];unsigned count=0;
            for(unsigned i=0;i<slot_count;++i){
                if(slots[i].state!=2)continue;
                if(last_chosen&&int32_t(slots[i].serial-last_chosen)<=0){slots[i].state=0;LOST(lost_drop);continue;}
                unsigned j=count++;
                while(j&&int32_t(slots[i].serial-slots[order[j-1]].serial)>0){order[j]=order[j-1];--j;}
                order[j]=int(i);
            }
            // Show the snapshot that has `depth` newer ones; with fewer, wait up to 20 ms for the next,
            // then show the oldest. Under RAM_G thrash show the newest and queue nothing ahead.
            const unsigned depth=thrash||!first_presented.load()?0u:delay<2||slot_count>=4?delay:1u;
            if(count>depth)chosen=order[depth];
            else if(count&&ms_core->millis()-slots[order[0]].published_ms>=20)chosen=order[count-1];
            if(chosen>=0){
                slots[chosen].state=3;
                if(slots[chosen].ahead)++ahead_shown;
                if(thrash)++thrash_frames;
                reading=chosen;last_chosen=slots[chosen].serial;
                // Older snapshots are never shown now.
                for(unsigned k=0;k<count;++k)
                    if(int32_t(slots[order[k]].serial-slots[chosen].serial)<0){slots[order[k]].state=0;LOST(lost_drop);}
            }
            // Queue the banks of the waiting snapshot closest to its turn that has not had its lookahead.
            if(depth)for(unsigned k=0;k<count;++k){
                const int i=order[k];
                if(i!=chosen&&slots[i].state==2&&!slots[i].ahead)next=i;
            }
            if(next>=0)slots[next].state=4;   // pinned while its banks are queued
        }
        const uint32_t chosen_serial=chosen>=0?slots[chosen].serial:0;
        ms_core->mutex_unlock(plan_mutex);
        if(next>=0){
            const uint32_t ahead_began=ms_cycles();
            const bool queued=ms_object_lookahead(*slots[next].scene);
            lookahead_cyc+=ms_cycles()-ahead_began;
#ifdef MS_PREP_PROF
            lc.part[LC_AHEAD]+=ms_cycles()-ahead_began;
#endif
            ms_core->mutex_lock(plan_mutex);if(slots[next].state==4){slots[next].state=2;slots[next].ahead=queued;}ms_core->mutex_unlock(plan_mutex);
        }
        if(chosen<0){
            const uint32_t slept=ms_core->millis();
            LC_TIME(LC_IDLE,ms_core->signal_wait(plan_ready,5));
            last_sleep=ms_core->millis();idle_ms+=last_sleep-slept;
        }else{
            uint32_t render_began=ms_core->millis(),cycles_began=ms_cycles(),wait_began=ms_gpu_wait_cycles();
#ifdef MS_PREP_PROF
            const uint32_t lc_frame=ms_cycles();for(unsigned i=0;i<8;++i)fp_before[i]=ms_frame_prof[i];
#endif
            if(!ms_gpu_frame(*slots[chosen].scene,retry))break;
#ifdef MS_PREP_PROF
            {uint32_t parts=0;for(unsigned i=0;i<7;++i){const uint32_t v=ms_frame_prof[i]-fp_before[i];lc.part[LC_PREP+i]+=v;parts+=v;}
             lc.part[LC_PRE]+=ms_cycles()-lc_frame-parts;lc.part[LC_RG]+=ms_frame_prof[7]-fp_before[7];}
#endif
            first_consumed.store(true,std::memory_order_release);
            const bool presented=ms_gpu_presented();
            if(ms_gpu_pending()){
                ++pending_attempts;
            }else{
                snapshot_done();
                if(!presented)++capacity_skips;
#ifdef MS_PREP_PROF
                lc_end();
#endif
            }
            if(presented){
                render_cpu+=(ms_cycles()-cycles_began)-(ms_gpu_wait_cycles()-wait_began);
                const uint32_t presented_at=ms_core->millis();
                unsigned render_spent=presented_at-render_began;render_sum+=render_spent;if(render_spent>render_max)render_max=render_spent;
                unsigned gap=presented_at-last_output;if(gap>max_output_gap)max_output_gap=gap;last_output=presented_at;
                unsigned uploaded,copied,hits,decodes;ms_gpu_stats(uploaded,copied,hits,decodes);
                {unsigned programs;ms_gpu_direct_stats(unused,programs);program_sum+=programs;}
                upload_bytes+=uploaded;copy_bytes+=copied;texture_hits+=hits;
                unsigned tx,calls,reads,bytes,programs;ms_gpu_work(tx,calls,reads,bytes,programs);objects+=programs;
                draw_sum+=copied>>10;miss_sum+=reads;palette_sum+=bytes;if(programs>words_max)words_max=programs;
                shown=chosen_serial;
                {unsigned sources,hud;ms_gpu_object_stats(sources,hud,lookup_hits,lookup_searches);universal_sum+=sources;hud_sum+=hud;}
                if(!first_presented.load()) {if(!ms_audio_enable())break;ms_set_playing();first_presented.store(true,std::memory_order_release);add_delay_slot();}
                ++rendered;
            }
        }
        uint32_t now=ms_core->millis();
        if(now-window>=5000) {
#ifdef MS_PREP_PROF
            const uint32_t lc_log=ms_cycles();
#endif
            // Каждые 5 с — одна короткая строка «MS W»: журнал платы хранит ~200 строк, так в нём
            // помещается ~8 минут игры. Полный набор строк — раз в 24 окна (2 минуты).
            const bool verbose=ms_log_verbose.load(std::memory_order_relaxed);
            unsigned tx,calls,reads,bytes,words;
            ms_gpu_work(tx,calls,reads,bytes,words);
            unsigned frames=ms_frames.load();
            unsigned logic_frames=frames-logic_start,logic_sum=logic_ms_sum.exchange(0),logic_max=logic_ms_max.exchange(0);
            uint32_t ph[10];ms_gpu_phases(ph);const unsigned rn=rendered?rendered:1;
            unsigned d[7];ms_object_dma_diag(d);unsigned parts,kb;ms_object_part_diag(parts,kb);
            const auto io=ms_file.statistics();
            {const unsigned lf=logic_frames*10000/(now-window),rf=rendered*10000/(now-window);
             // d — показ на кадр позже; t — кадров, когда он снят из-за пробуксовки RAM_G; p/la/o — тысячи тактов на показанный кадр: подготовка, заказ
             // банков следующего снимка, HUD+палитры+список+прогноз; id — мс сна отрисовки;
             // e6 — банки/мс/обмены E6 (до трёх банков за обмен), h — обмены по времени <5,<8,<12,>=12 мс;
             // dm — загрузки по требованию кадра; ah — показано/затёрто снимков с заранее заказанными банками; y — мс уступок загрузчика (delay); rf — мс ожидания FIFO отрисовкой.
             ms_core->log("MS W%u d%u t%u r%u.%u L%u p%u la%u o%u id%u e6 %u/%u/%u h%u,%u,%u,%u sd%u/%u e4 %u/%u dm%u ah%u/%u gap%u y%u rf%u",
                 wnd,slot_count>=4||delay<2?delay:1u,thrash_frames,rf/10,rf%10,lf,ph[6]/rn/1000,lookahead_cyc/rn/1000,(ph[7]+ph[2]+ph[4]+ph[3])/rn/1000,idle_ms,
                 io.gfx_calls-io_previous.gfx_calls,io.gfx_ms-io_previous.gfx_ms,io.gfx_exchanges-io_previous.gfx_exchanges,
                 io.gfx_hist[0]-io_previous.gfx_hist[0],io.gfx_hist[1]-io_previous.gfx_hist[1],
                 io.gfx_hist[2]-io_previous.gfx_hist[2],io.gfx_hist[3]-io_previous.gfx_hist[3],
                 io.warm_calls-io_previous.warm_calls,io.warm_ms-io_previous.warm_ms,
                 io.read_calls-io_previous.read_calls,io.read_ms-io_previous.read_ms,
                 d[3]+d[4]+d[5]+d[6],ahead_shown,ahead_lost,max_output_gap,ms_assets.take_yield_ms(),ms_object_render_fifo_wait_ms());}
            // Z80 side of the E6 banks in this window: DMA busy polls (49 T each), FIFO-space polls while
            // BL616 inflates, SD sectors read into the Evo cache; with the e6 banks/ms of MS W they split the time.
            // st: background strips loaded / their RAM_G KiB / hint calls for strips just off screen.
            {unsigned sl,skb,sh;ms_object_strip_stats(sl,skb,sh);
             ms_core->log("MS Z dma%u sp%u fill%u st%u/%uK/%u",io.z_dma-io_previous.z_dma,io.z_space-io_previous.z_space,io.z_fill-io_previous.z_fill,sl,skb,sh);}
            // USB drive (MSLUG.DAT copy, optional): b/r — banks and raw slices of the USB loader, z/g — their zlib and
            // RAM_G KiB, rd — ms reading them, lk — ms waiting for the command FIFO lock, bl — ms of BL616 inflating;
            // all — every USB read of the window (graphics, sound, PROM): reads/KiB/ms, max — the longest read in ms.
            // RAM_G: loaded banks evicted in the window by a captured prefetch (cap), a frame's demand (dem), no free
            // descriptor (slot); banks loaded now and their KiB of the pool; re — loads of banks evicted <10 s before,
            // hot — loaded banks kept as the repeating working set (MS_DMA_HEAT).
            {unsigned ev[8];ms_object_evictions(ev);
             ms_core->log("MS EV cap%u dem%u slot%u live%u %uK/%uK re%u hot%u",ev[0],ev[1],ev[2],ev[3],ev[4]/2,ev[5]/2,ev[6],ev[7]);}
#if MS_RAMG_COMPOSITION
            // KiB of RAM_G: normal / until used / transition / scene retention; ahead not drawn; shown <5 s; unseen >20 s; loading.
            // ovl — KiB of banks overlapping another loaded bank (pairs); KiB in 16 KiB / 32 KiB / other entries.
            {unsigned c[13];ms_object_composition(c);
             ms_core->log("MS EC n%u u%u t%u s%u ahead%u seen%u old%u q%u ovl%u/%u sz%u/%u/%u",c[0]/2,c[1]/2,c[2]/2,c[3]/2,c[4]/2,
                          c[5]/2,c[6]/2,c[7]/2,c[8]/2,c[9],c[10]/2,c[11]/2,c[12]/2);}
#endif
            // Level prefetch plan: q — banks it queued in the window, full — times it met a full RAM_G queue.
            if(ms_object_level_plan()){unsigned q,full;ms_object_level_window(q,full);ms_core->log("MS LV q%u full%u",q,full);}
            {static MsUsbStats usb_previous{};unsigned u[7];ms_object_usb_window(u);const auto us=ms_usb_stats();
             if(ms_usb_active()||us.reads!=usb_previous.reads)
                 ms_core->log("MS U b%u r%u z%uK g%uK rd%u lk%u bl%u all %u/%uK/%u max%u%s",u[0],u[1],u[2]/1024,u[3]/1024,u[4],u[5],u[6],
                              us.reads-usb_previous.reads,(us.bytes-usb_previous.bytes)/1024,us.ms-usb_previous.ms,us.longest_ms,
                              ms_usb_active()?"":" off");
             usb_previous=us;}
#ifdef MS_PREP_PROF
            {const unsigned shown=rendered?rendered:1,real=ms_prep_prof[5]?ms_prep_prof[5]:1;
             ms_core->log("MS PREP Kcyc/shown sprites=%u ahead=%u cull=%u build=%u hud=%u; calls real=%u ahead=%u built=%u spans=%u/%u sprites=%u",
                 ms_prep_prof[0]/shown/1000,ms_prep_prof[1]/shown/1000,ms_prep_prof[2]/shown/1000,ms_prep_prof[3]/shown/1000,ms_prep_prof[4]/shown/1000,
                 ms_prep_prof[10],ms_prep_prof[9],ms_prep_prof[5],ms_prep_prof[6]/real,ms_prep_prof[7]/real,ms_prep_prof[8]/real);
             ms_core->log("MS PREP2 Kcyc/shown palettes=%u/%u opacity=%u/%u find=%u/%u source=%u/%u banks=%u",
                 ms_prep_prof[12]/shown/1000,ms_prep_prof[13]/shown,ms_prep_prof[14]/shown/1000,ms_prep_prof[15]/shown,
                 ms_prep_prof[20]/shown/1000,ms_prep_prof[21]/shown,ms_prep_prof[18]/shown/1000,ms_prep_prof[17]/shown,ms_prep_prof[19]/shown);
             ms_core->log("MS PREP3 limitedPrepares=%u sprites=%u rowsKcyc=%u runsKcyc=%u skippedAhead=%u lineLoop=%u fast=%u cached=%u",
                 ms_prep_prof[28],ms_prep_prof[29],ms_prep_prof[26]/shown/1000,ms_prep_prof[27]/shown/1000,ms_prep_prof[30],ms_prep_prof[23],ms_prep_prof[24],ms_prep_prof[25]);
             // Вывод кадра по частям в каждом окне (обычная сборка пишет MS PIPE раз в 24 окна).
             ms_core->log("MS PIPE2 prep=%u hud=%u pal=%u pred=%u swap=%u sub=%u palW=%u fence=%u dlW=%u",ph[6]/rn/1000,ph[7]/rn/1000,
                 ph[2]/rn/1000,ph[3]/rn/1000,ph[0]/rn/1000,ph[4]/rn/1000,ms_prep_prof[11]/shown/1000,ms_prep_prof[16]/shown/1000,ms_prep_prof[31]/shown/1000);
             // Банки из кэша прошлых кадров (без source()) и их общая отметка touch().
             ms_core->log("MS PREP4 knownHits=%u/shown touches=%u reruns=%u touchKcyc=%u joinable=%u+%u/real joined=%u/real",
                 ms_prep_prof[32]/shown,ms_prep_prof[33],ms_prep_prof[34],ms_prep_prof[35]/shown/1000,
                 ms_prep_prof[36]/real,ms_prep_prof[37]/real,ms_prep_prof[38]/real);
             for(auto& v:ms_prep_prof)v=0;}
            {   // Долгие кадры: потери снимков за окно, циклы по длине (без потери/с потерей) в кадрах логики,
                // средние тысячи тактов по частям цикла и три самых долгих цикла окна.
                const unsigned base[4]{lost_over.load(),lost_nopub.load(),lost_drop.load(),lost_repl.load()};
                ms_core->log("MS LONG lost over=%u nopub=%u drop=%u repl=%u; ok/loss <1f=%u/%u <1.5f=%u/%u <2f=%u/%u <3f=%u/%u >=3f=%u/%u lmax=%u",
                    base[0]-lw_base[0],base[1]-lw_base[1],base[2]-lw_base[2],base[3]-lw_base[3],
                    lw_hist[0][0],lw_hist[1][0],lw_hist[0][1],lw_hist[1][1],lw_hist[0][2],lw_hist[1][2],lw_hist[0][3],lw_hist[1][3],lw_hist[0][4],lw_hist[1][4],logic_max);
                // Kcyc: средние по циклам без потери (ok) и с потерей (loss), затем три самых долгих цикла (w).
                auto record=[&](const char* tag,unsigned n,unsigned lost,const unsigned* a){
                    ms_core->log("MS LONG %s n=%u lost=%u tot=%u idle=%u yld=%u la=%u pre=%u prep=%u swap=%u cmd=%u",
                        tag,n,lost,a[LC_COUNT],a[0],a[1],a[2],a[3],a[4],a[5],a[6]);
                    ms_core->log("MS LONG %s2 hud=%u rg=%u pal=%u dl=%u pred=%u bank=%u pf=%u log=%u rest=%u",
                        tag,a[7],a[LC_RG],a[8],a[9],a[10],a[11],a[12],a[13],a[14]);
                };
                for(unsigned k=0;k<2;++k){
                    const unsigned n=lw_n[k]?lw_n[k]:1;unsigned a[LC_COUNT+1];uint64_t total=0;
                    for(unsigned i=0;i<LC_COUNT;++i){a[i]=unsigned(lw_sum[k][i]/n/1000);if(i<=LC_REST)total+=lw_sum[k][i];}
                    a[LC_COUNT]=unsigned(total/n/1000);
                    record(k?"loss":"ok",lw_n[k],0,a);
                }
                for(const auto& w:lw_worst)if(w.total){unsigned a[LC_COUNT+1];
                    for(unsigned i=0;i<LC_COUNT;++i)a[i]=unsigned(w.part[i]/1000);
                    a[LC_COUNT]=unsigned(w.total/1000);
                    record("w",1,w.lost,a);}
                for(unsigned i=0;i<4;++i)lw_base[i]=base[i];
                for(auto& row:lw_sum)for(auto& v:row)v=0;
                for(auto& row:lw_hist)for(auto& v:row)v=0;
                lw_n[0]=lw_n[1]=0;for(auto& w:lw_worst)w=LongCycle{};}
#endif
            if(verbose){
            ms_core->log("MS TICK Kcyc delay1=%u wait1=%u wait5=%u wait10=%u total=%u ms=%u",tick[0],tick[1],tick[2],tick[3],tick[4],tick[5]);
            // Времена в мс: логика и подготовка кадра ESP (среднее*10 и максимум);
            // drawKpx — тысяч точек, отправленных FT на кадр, в среднем.
            ms_core->log("MS PERF logic=%u shown=%u rendered=%u ms=%u logicMs10=%u logicMax=%u renderMs10=%u renderMax=%u PROMmiss=%u",logic_frames,shown,rendered,now-window,
                logic_frames?logic_sum*10/logic_frames:0,logic_max,rendered?render_sum*10/rendered:0,render_max,program.misses());
            // Промахи кэша ПЗУ с начала игры: распакованные из PSRAM и прочитанные с SD (их мс).
            ms_core->log("MS PROM misses=%u decoded=%u sdReads=%u sdMs=%u",program.misses(),hot_program.decoded(),
                         prom_sd_reads,prom_sd_ms);
            {unsigned lf=logic_frames*10000/(now-window),rf=rendered*10000/(now-window),fm=rendered?(now-window)*10/rendered:0,wm=rendered?render_sum*10/rendered:0;
             if(rendered)ms_core->log("MS FPS logic=%u.%u render=%u.%u frameMs=%u.%u submitMs=%u.%u maxMs=%u",lf/10,lf%10,rf/10,rf%10,fm/10,fm%10,wm/10,wm%10,render_max);
             else ms_core->log("MS FPS logic=%u.%u render=0.0 frameMs=n/a submitMs=n/a maxMs=n/a",lf/10,lf%10);}
            ms_core->log("MS OUTPUT pendingAttempts=%u capacitySkips=%u sinceOutputMs=%u maxOutputGapMs=%u readyReplacements=%u heldTotal=%u",
                         pending_attempts,capacity_skips,now-last_output,max_output_gap,ready_replacements,ms_object_held_frames());
            ms_core->log("MS RAMG frameKB avg=%u max=%u usedParts=%u usedKB=%u; demand evicted<60=%u <300=%u older=%u first=%u",
                         d[2]?d[0]/d[2]/2:0,d[1]/2,parts,kb,d[3],d[4],d[5],d[6]);
            ms_core->log("MS CORE0 restWindows=%u audioJoined=%u assetsJoined=%u",
                         rest_windows.exchange(0),audio_joins.exchange(0),asset_joins.exchange(0));
            ms_core->log("MS STACK used=%u of %u",unsigned(stack_top-ms::ms_stack_low),LOGIC_STACK);
            {uint32_t p[MS_PROF_COUNT];for(unsigned i=0;i<MS_PROF_COUNT;++i){p[i]=ms_prof[i];ms_prof[i]=0;}
             unsigned n=logic_frames?logic_frames:1;
             ms_core->log("MS LOGIC elapsedKcyc/frame total=%u nativeCpp=%u video=%u timer=%u soundCommands=%u",p[MS_PROF_FRAME]/n/1000,p[MS_PROF_EXEC]/n/1000,p[MS_PROF_VIDEO]/n/1000,p[MS_PROF_TIMER]/n/1000,p[MS_PROF_AUDIO]/n/1000);}
            {uint32_t f=ms_audio_prof[1],b=ms_audio_prof[2];ms_audio_prof[0]=ms_audio_prof[1]=ms_audio_prof[2]=0;
             ms_core->log("MS TASK elapsedKcyc renderCore1/frame=%u audioCore0/block=%u blocks=%u",rendered?render_cpu/rendered/1000:0,b?f/b/1000:0,b);
             ms_core->log("MS PIPE elapsedKcyc/frame prepare=%u HUD=%u paletteTX=%u predict=%u previousSwap=%u submit=%u skippedPrepare=%u preparePasses=%u",ph[6]/rn/1000,ph[7]/rn/1000,ph[2]/rn/1000,ph[3]/rn/1000,ph[0]/rn/1000,ph[4]/rn/1000,ph[8],ph[9]);}
            ms_core->log("MS GPU upload=%u palette=%u misses=%u hits=%u TXms=%u TXcalls=%u drawKpx=%u wordsMax=%u",upload_bytes,palette_sum,miss_sum,texture_hits,tx-tx_start,calls-calls_start,rendered?draw_sum/rendered:0,words_max);
            // Сколько байт за всё время чтения пришло из закреплённого HOT (ОЗУ Evo) и с карты.
            ms_core->log("MS FILE hotKB=%u coldKB=%u",ms_file.hot_bytes()>>10,ms_file.cold_bytes()>>10);
            {const auto& s=io;ms_core->log("MS IO E4 calls=%u bytes=%u ms=%u serialWaitMs=%u; E6 calls=%u bytes=%u ms=%u serialWaitMs=%u; SD16 pages=%u ms=%u",
                s.read_calls-io_previous.read_calls,s.read_bytes-io_previous.read_bytes,s.read_ms-io_previous.read_ms,s.read_wait_ms-io_previous.read_wait_ms,
                s.gfx_calls-io_previous.gfx_calls,s.gfx_bytes-io_previous.gfx_bytes,s.gfx_ms-io_previous.gfx_ms,s.gfx_wait_ms-io_previous.gfx_wait_ms,
                s.warm_calls-io_previous.warm_calls,s.warm_ms-io_previous.warm_ms);
             ms_core->log("MS GPU DMA EvoBytes=%u residentPrograms=%u nativeAudio=1 audioCore=0 renderCore=1",
                 s.gfx_bytes-io_previous.gfx_bytes,program_sum);}
            {unsigned loaded,used,reclaimed,reclaimed_used;ms_object_prefetch_stats(loaded,used,reclaimed,reclaimed_used);
             unsigned sends,banks;ms_object_lookahead_stats(sends,banks);
             ms_core->log("MS AHEAD RAM_G loaded=%u used=%u capturedReclaims=%u capturedUsed=%u lookahead=%u/%u",loaded,used,reclaimed,reclaimed_used,sends,banks);}
            ms_core->log("MS OBJECT universalSources=%u HUDcopyBytes=%u catalogHits=%u searches=%u ESPtexelDecode=0 format=%s",universal_sum,hud_sum,lookup_hits,lookup_searches,ms_hq_texture_at?"PALETTED8/ARGB8888":"PALETTED4444");
            }else{
                rest_windows.exchange(0);audio_joins.exchange(0);asset_joins.exchange(0);
                for(unsigned i=0;i<MS_PROF_COUNT;++i)ms_prof[i]=0;
                ms_audio_prof[0]=ms_audio_prof[1]=ms_audio_prof[2]=0;
            }
            ms_object_log_packed_banks(verbose);
            io_previous=io;
            ++wnd;
            ms_log_verbose.store(wnd%24==0,std::memory_order_relaxed);
            // Сравнение на плате в одних и тех же сценах: показ на кадр позже включается и
            // выключается каждые 6 окон (30 с); режим окна — поле d строки MS W.
            delay=MS_DISPLAY_DELAY>1&&(wnd/6)%2?MS_DISPLAY_DELAY-1:MS_DISPLAY_DELAY;
            lookahead_cyc=0;idle_ms=0;thrash_frames=0;
#ifdef MS_PREP_PROF
            lc.part[LC_LOG]+=ms_cycles()-lc_log;
#endif
            window=now;rendered=0;logic_start=frames;upload_bytes=copy_bytes=texture_hits=0;
            tx_start=tx;calls_start=calls;objects=0;render_cpu=0;render_sum=render_max=draw_sum=miss_sum=palette_sum=words_max=0;program_sum=universal_sum=hud_sum=0;
            pending_attempts=capacity_skips=max_output_gap=ready_replacements=0;
            ms_core->mutex_lock(plan_mutex);ahead_shown=ahead_lost=0;ms_core->mutex_unlock(plan_mutex);
        }
        if(chosen>=0&&ms_gpu_pending()){
            // While a frame is held for its banks, the newest snapshot queues its own banks (lookahead).
            if(first_presented.load()&&now-last_prefetch>=16&&!thrash){
                last_prefetch=now;
                bool replaced=false;LC_TIME(LC_PF,replaced=prefetch_snapshot());
                if(replaced){++ready_replacements;continue;}
            }
            const uint32_t slept=ms_core->millis();
            LC_TIME(LC_BANK,ms_core->signal_wait(plan_ready,5));   // будит и пришедший банк (ms_render_wake)
            idle_ms+=ms_core->millis()-slept;
        }
        // Рендер обычно ждёт снимок (и тогда спит); если он сам не успевает,
        // уступаем ядро IDLE1 не чаще раза в 50 мс, а не 1 мс на каждый кадр.
        if(ms_core->millis()-last_sleep>=50){const uint32_t slept=ms_core->millis();LC_TIME(LC_YIELD,ms_core->delay(1));last_sleep=ms_core->millis();idle_ms+=last_sleep-slept;}
    }
    ms_running.store(false);ms_core->pcm_pause(1);ms_core->pcm_flush();ms_file.cancel();
    ms_logic_join();
    return true;
}
