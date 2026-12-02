// SPDX-License-Identifier: MIT
#include "port.h"
#include "object_gpu.h"
#include "scene_bank_plan.h"
#include "demo_bank_plan.h"
#include "transition_banks.h"
#include "object_assets.h"
#include "object_video.h"
#include "object_hud.h"
#include "object_dma.h"
#include "ft_upload_cache.h"
#include "hq_color.h"
#include "core_pmu.h"
#include "level_plan_data.h"
#include <cstring>
#include <cstdio>
#include <new>
// Сборка для эмулятора (MS_PREP_PROF): такты вывода кадра по частям в ms_prep_prof (src/object_video.cpp):
// 11 — палитры в RAM_G, 16 — ожидание очереди BL616 (fence), 31 — запись списка в RAM_DL.
#ifdef MS_PREP_PROF
extern uint32_t ms_prep_prof[40];
#define GPU_MARK(name) const uint32_t name=ms_cycles()
#define GPU_ADD(slot,since) (ms_prep_prof[slot]+=ms_cycles()-(since))
// Долгие кадры (game.cpp, MS LONG): такты частей ms_object_frame нарастающим итогом, без сброса:
// 0 подготовка, 1 ожидание прошлой смены списка, 2 очередь команд, 3 HUD, 4 палитры и fence, 5 список и смена, 6 прогноз;
// 7 — ожидание замка RAM_G (входит в 3 или 4: его держит обмен E6 загрузчика).
uint32_t ms_frame_prof[8];
#define FRAME_ADD(slot,cycles) (ms_frame_prof[slot]+=(cycles))
#else
#define FRAME_ADD(slot,cycles) ((void)0)
#define GPU_MARK(name)
#define GPU_ADD(slot,since) ((void)0)
#endif
// Сборка для эмулятора (idf.py -D MS_VIDEO_VERIFY=1): каждый кадр эталон k21j (verify/object_video_ref.*)
// строит список по тому же снимку, и новый ObjectVideo должен дать его слово в слово.
#ifdef MS_VIDEO_VERIFY
#include "object_video_ref.h"
#endif
namespace {
using namespace mslug;
constexpr uint32_t palette_bytes=65536,palette_at=0x300000-3*palette_bytes;
constexpr uint32_t hud_at=palette_at-3*ObjectHud::bytes;
static_assert(ms_texture_end+512<=hud_at && hud_at%512==0);
// The 802816-byte loader remains visible until the first game swap retires.
constexpr uint32_t loader_end=0xd0000;
constexpr unsigned hint_limit=4;
// Ten 32 KiB banks fit the Evo FIFO scan budget when it is empty.
constexpr unsigned captured_hint_limit=10;
struct SceneHints {
    static_assert(DemoBankPlan::limit<=captured_hint_limit);
    uint8_t packet[1+6*captured_hint_limit]{};
    void add(uint32_t file,unsigned bytes,unsigned limit=hint_limit){
        // 8 KiB split banks and background strips pass here too; the Evo packet itself carries only
        // 16 KiB pages (send_hints). The size byte is bytes/256 (128 = 32 KiB).
        if(packet[0]>=limit||(file&511)||(bytes&511)||!bytes||bytes>65024)return;
        uint8_t range[6];
        for(unsigned i=0;i<4;++i)range[i]=uint8_t(file>>(8*i));
        range[4]=0;range[5]=uint8_t(bytes>>8);
        for(unsigned n=0;n<packet[0];++n)if(!std::memcmp(packet+1+n*6,range,4))return;
        std::memcpy(packet+1+packet[0]*6,range,sizeof range);
        ++packet[0];
    }
    unsigned size()const{return 1+6*packet[0];}
    bool send()const{return !packet[0]||ms_core->event(0xe7,packet,size(),0)==ZM_OK;}
    ObjectReady probe(uint32_t file,unsigned bytes,uint32_t* ramg);
};
struct Palette {uint32_t hash;uint16_t offset,count;};
struct LivePalette {Palette colors;const uint32_t* native;uint32_t record;unsigned from;};
constexpr unsigned hq_palette_banks=2;
constexpr uint32_t hq_palette_bytes=256*1024,hq_palette_at=0x300000-hq_palette_banks*hq_palette_bytes;
constexpr unsigned staged_colors=4096;
// Only the render task touches entries and records. The I/O task fills input
// and publishes its completion with book_job before the renderer copies it.
struct ColdStorage {
    struct Book {uint32_t at,epoch;uint16_t half_offset,next;};
    Book books[1024];
    uint16_t heads[256]{};
    unsigned count=0,used=0;
    uint8_t records[128*1024];
    static_assert(sizeof(records)/2-1<=UINT16_MAX, "Even record offsets must fit the book index");
    alignas(4) uint8_t input[16384];
    uint32_t upload[FtUploadCache::page_bytes/4];
    static unsigned bucket(uint32_t at){return ((at>>1)^(at>>9)^(at>>17))&255;}
    const uint8_t* find(uint32_t at,unsigned epoch,bool pin=true){
        for(unsigned link=heads[bucket(at)];link;){
            auto& b=books[link-1];
            if(b.at==at){
                if(pin)b.epoch=epoch;
                return records+2u*b.half_offset;
            }
            link=b.next;
        }
        return nullptr;
    }
    ObjectReady insert(uint32_t at,unsigned epoch,unsigned remaining,const uint8_t** out){
        const uint8_t* src=input+(at&16383);
        const unsigned len=unsigned(src[0])|(unsigned(src[1])<<8);
        if(len<2||(len&1)||len>2048-(at&2047)||len>remaining)return ObjectReady::failed;
        if(count==1024||len>sizeof(records)-used){
            unsigned keep=0,end=0;
            std::memset(heads,0,sizeof heads);
            for(unsigned i=0;i<count;++i){
                Book book=books[i];
                if(book.epoch!=epoch)continue;
                const unsigned offset=2u*book.half_offset;
                const uint8_t* p=records+offset;
                const unsigned size=unsigned(p[0])|(unsigned(p[1])<<8);
                if(end!=offset)std::memmove(records+end,p,size);
                auto& head=heads[bucket(book.at)];
                book.half_offset=uint16_t(end/2);book.next=head;
                books[keep++]=book;head=uint16_t(keep);end+=size;
            }
            count=keep;used=end;
            if(count==1024||len>sizeof(records)-used)return ObjectReady::capacity;
        }
        auto& head=heads[bucket(at)];
        books[count++]={at,epoch,uint16_t(used/2),head};
        head=uint16_t(count);
        std::memcpy(records+used,src,len);*out=records+used;used+=len;
        return ObjectReady::ready;
    }
};
struct State {
    ObjectHq hq{};
    uint8_t* hq_info=nullptr;
    uint8_t* hq_metadata=nullptr;
    void* sprite_index=nullptr;
    uint8_t* fix_index=nullptr;
    uint8_t* book_pages[ObjectHq::cells/ObjectHq::cells_per_page]{};
    static_assert(ObjectHq::cells%ObjectHq::cells_per_page==0);
    ColdStorage* cold=nullptr;
    unsigned book_epoch=1;
    std::atomic<unsigned> book_job{0};
    std::atomic<unsigned> book_reads{0};
    uint32_t book_request=0,book_page=UINT32_MAX;
    uint32_t missing_books[96];
    unsigned missing_count=0,batched_pages=0,batched_records=0,book_wire_bytes=0;
    unsigned book_first_line=0,book_end_line=0,book_valid=0;
    bool book_wait=false;
    uint32_t* hq_colors=nullptr;
    uint16_t* colors=nullptr;
    LivePalette* hq_palettes=nullptr;
    ~State(){
        if(cold){cold->~ColdStorage();ms_core->free(cold);}
        if(hq_info)ms_core->free(hq_info);
        if(hq_metadata)ms_core->free(hq_metadata);
        if(sprite_index)ms_core->free(sprite_index);
        if(fix_index)ms_core->free(fix_index);
        for(auto* page:book_pages)if(page)ms_core->free(page);
        if(hq_colors)ms_core->free(hq_colors);
        if(colors)ms_core->free(colors);
        if(hq_palettes)ms_core->free(hq_palettes);
    }
    ObjectAssets assets;ObjectDma dma;ObjectHud hud;ObjectVideo video;FtCommands commands;FtUploadCache palette_shadow;
#ifdef MS_VIDEO_VERIFY
    ObjectVideoRef ref_video;   // эталон k21j: тот же кадр, список сверяется слово в слово (только эмулятор)
    unsigned verify_compared=0,verify_skipped=0,verify_logged=0,verify_pictures=0;
    unsigned verify_prog=0;
    // Сверка сжатых спрайтов (verify_zoom): копия сцены, своя пара списков, счётчики.
    ObjectScene zoom_scene;ObjectVideo zoom_video;ObjectVideoRef zoom_ref;
    unsigned zoom_calls=0,zoom_notready=0,zoom_compared=0,zoom_skipped=0,zoom_prog=0,zoom_spans=0,zoom_ref_spans=0,zoom_words=0,zoom_legacy_words=0;
    // Прямоугольники обоих перед cull() и полоса картинки по 16 строк: хеш слоёв каждого пикселя.
    mslug::VerifySpan verify_new[mslug::ObjectVideo::max_spans],verify_ref[mslug::ObjectVideo::max_spans];
    uint32_t band_new[16*320],band_ref[16*320];
    // Сжатая запись списка и прежняя запись тех же прямоугольников (сверка вызовов рисования).
    uint32_t dl_legacy[3072];
    unsigned verify_compact=0,verify_saved=0,verify_legacy_words=0,verify_legacy_list=0;
    uint32_t draws_compact[2048],draws_legacy[2048];   // хеш каждого вызова рисования (decode_draws)
#endif
    ZoomColumnCatalog columns;
    const ZoomColumnCatalog* active_columns=nullptr;
    bool reported_columns=false;
    Palette palettes[128]{};uint16_t scratch[256]{};
    void* mutex=nullptr;void* ramg_mutex=nullptr;unsigned bank=0,frames=0,retired_frames=0,palette_count=0,palette_used=0,bank_at=0;
    void* command_mutex=nullptr;
    std::atomic<unsigned> packed_banks{0},packed_bytes{0},packed_ms{0},packed_retries{0};
    // Background strips: loads and their RAM_G KiB; hints for strips just off screen.
    std::atomic<unsigned> strip_loads{0},strip_bytes{0},strip_hints{0};
    std::atomic<unsigned> worker_fifo_wait_ms{0},raw_cut_bytes{0},raw_cut_ms{0};
    unsigned renderer_fifo_wait_ms=0,last_shared_warms=0;
    unsigned previous_dma=0,previous_transfers=0;bool presented=false,pending=false;
    bool dual_dl=false;
    unsigned patched_lists=0,list_bytes=0,list_patch_bytes=0;
    uint32_t swap_submitted_at=0;
    unsigned waited_progress=0;
    std::atomic<bool> started{false};MsObjectMetrics metrics{};
    std::atomic<bool> submitting{false};
    SceneHints previous_hint;
    bool previous_hint_captured=false;
    uint32_t last_hint_ms=0,last_prediction_ms=0;
    uint32_t last_capacity_log_ms=0;
    // The largest built list of the last 5 s and its words by kind (MS DLMAX).
    unsigned dl_max_words=0,dl_max_spans=0,dl_max_mix[10]{},dl_max_prog=0,dl_max_points=0;uint32_t dl_max_log_ms=0;
    unsigned parked_transitions=0;
    // Список кадра построен, а его банки ещё грузятся: кадр выводится без повторной подготовки, как
    // только они придут (адрес банка в RAM_G известен с момента заявки).
    bool held=false;unsigned held_frames=0;
    unsigned lookahead_sends=0,lookahead_banks=0;
    uint32_t wait_started_ms=0,last_wait_log_ms=0;
    mslug::FileChannel::Stats wait_io{};   // loader I/O counters when the current bank wait began
    unsigned next_scene_bank=0;
    uint32_t last_scene_prefetch_ms=0;
    std::atomic<unsigned> visible_swaps{0};
    unsigned next_boot_swap=32;
    unsigned start_cursor=0,boot_cursor=0,return_cursor=0,hint_cursor=0;
    uint32_t return_cue=0,last_residency_check=0;
    unsigned transition_group=0;
    bool return_sampled=false;
    DemoBankQueue demo_queue;
    uint32_t demo_files[DemoBankPlan::limit]{};
    uint32_t demo_cue=0;
    unsigned demo_file_busy=0,demo_audio_busy=0,demo_dma_busy=0,demo_queued=0;
    bool demo_evo_hint=false;
};
State* state;
// Подготовка кадра (ObjectVideo::prepare) на CPU1 по счётчикам PMU этого ядра. Окна — те же
// 300 кадров логики, что у замера логики, и пара событий задаётся номером окна: разные сборки
// меряются на одних и тех же кадрах игры. В лог — средние на одну подготовку (такты — в тысячах).
namespace render_pmu {
unsigned window=~0u,passes=0;
uint32_t a0,b0,c0;
uint64_t sum_a,sum_b,sum_c;
void begin(){
    const unsigned now=ms_frames.load(std::memory_order_relaxed)/300;
    if(now!=window){
        if(passes&&ms_log_verbose.load(std::memory_order_relaxed)){
            const auto& p=core_pmu::pairs[window%core_pmu::pair_count];
            ms_core->log("MS RPMU w%u passes=%u %s=%u %s=%u Kcyc=%u",window,passes,p.a,unsigned(sum_a/passes),
                         p.b,unsigned(sum_b/passes),unsigned(sum_c/passes/1000));
        }
        window=now;passes=0;sum_a=sum_b=sum_c=0;
        core_pmu::program(window%core_pmu::pair_count);
    }
    a0=core_pmu::rer(core_pmu::pm0);b0=core_pmu::rer(core_pmu::pm0+4);c0=ms_cycles();
}
void end(){
    sum_a+=core_pmu::rer(core_pmu::pm0)-a0;sum_b+=core_pmu::rer(core_pmu::pm0+4)-b0;sum_c+=ms_cycles()-c0;++passes;
}
}
ObjectReady SceneHints::probe(uint32_t file,unsigned bytes,uint32_t* ramg){
    if(state->dma.resident(file,bytes,*ramg))return ObjectReady::ready;
    add(file,bytes,captured_hint_limit);
    return ObjectReady::pending;
}
struct Wait {uint32_t at=ms_cycles();~Wait(){state->metrics.wait_cycles+=ms_cycles()-at;}};
struct CommandLock {
    void* mutex;
    explicit CommandLock(State& s):mutex(s.command_mutex){
        if(mutex)ms_core->mutex_lock(mutex);
    }
    void release(){if(mutex){ms_core->mutex_unlock(mutex);mutex=nullptr;}}
    ~CommandLock(){release();}
};
struct RamgLock {
    uint32_t wait_cycles=0;
    bool held=false;
    void acquire(){
        if(held)return;
        state->submitting.store(true,std::memory_order_release);
        const uint32_t began=ms_cycles();
        ms_core->mutex_lock(state->ramg_mutex);
        wait_cycles=ms_cycles()-began;
        state->metrics.wait_cycles+=wait_cycles;
        held=true;
    }
    void release(){
        if(!held)return;
        ms_core->mutex_unlock(state->ramg_mutex);
        held=false;
        state->submitting.store(false,std::memory_order_release);
        ms_assets.wake();
    }
    ~RamgLock(){release();}
};
void begin_ramg_write(void* context){static_cast<RamgLock*>(context)->acquire();}
bool read_asset(void*,uint32_t at,uint8_t* data,unsigned bytes){return ms_file.read(at,data,bytes);}
void* allocate(void*,unsigned bytes){return ms_alloc(bytes);}
void release(void*,void* p){ms_core->free(p);}
void lock(void*){ms_core->mutex_lock(state->mutex);}void unlock(void*){ms_core->mutex_unlock(state->mutex);}
void usb_wake();
void wake(void*){ms_assets.wake();usb_wake();}
bool warm(void*,uint32_t file){
    if(ms_file.warm_graphics(file))return true;
    if(ms_running.load())ms_core->log("MS WARM FAIL page=%08X st=%u",file,ms_file.graphics_status());
    return false;
}
uint32_t packed_warm_page(void*,uint32_t file,unsigned bytes){
    PackedBank bank;
    return ms_packed_bank(file,bank)&&bank.bytes==bytes?bank.packed&~16383u:0;
}
bool check_copy(uint32_t file,uint32_t at,unsigned bytes);
void count_strip(uint32_t file,unsigned bytes){
    const auto* strips=ms_strip_index();
    if(!strips||!strips->contains(file))return;
    state->strip_loads.fetch_add(1,std::memory_order_relaxed);
    state->strip_bytes.fetch_add(bytes,std::memory_order_relaxed);
}
bool direct(void*,uint32_t file,uint32_t at,unsigned bytes){
    // Worker on CPU0 owns this transfer; its time is not render CPU time.
    auto& s=*state;
    PackedBank bank;
    if(ms_packed_bank(file,bank)&&bank.bytes==bytes){
        const uint32_t queued=ms_core->millis();
        CommandLock command(s);
        if(!ms_running.load())return false;
        const uint32_t began=ms_core->millis();
        s.worker_fifo_wait_ms.fetch_add(began-queued,std::memory_order_relaxed);
        // A transfer can fail on the way (an Evo read error, a damaged stream
        // that faults BL616's INFLATE, a FIFO wait that ran out). The bank's
        // data is intact on SD: recover the ring and send it again.
        constexpr unsigned attempts=3;
        for(unsigned attempt=1;;++attempt){
            if(ms_file.graphics_packed(bank.packed,at,bank.stored,bank.stream,bank.bytes)&&s.commands.resync())break;
            if(!ms_running.load())return false;
            // status: 0 Evo done, 1 refused before RAM_CMD (Evo read), 2 failed while
            // streaming (older loaders), 3 REG_CMDB_SPACE invalid (BL616 fault), 4 FIFO
            // not freed in time, 5 wrong GETPTR end, 254 no answer, 255 not sent.
            // From 2 on, and with no answer, RAM_CMD may hold an unfinished INFLATE.
            const unsigned status=ms_file.graphics_status();
            mslug::FtCommands::Recovery seen;
            const bool recovered=s.commands.recover(seen,status>=2&&status!=255);
            // cmd=READ/WRITE as the failure left them (READ FFF: BL616 faulted on the
            // stream), after=... once recovered. The core keeps 136 characters a line.
            ms_core->log("MS BANK RETRY try=%u st=%u bank=%08X zlib=%u ramg=%06X cmd=%03X/%03X after=%03X/%03X reset=%u ok=%u",
                         attempt,status,file,bank.stream,at,unsigned(seen.failed_read),
                         unsigned(seen.failed_write),unsigned(seen.read),unsigned(seen.write),unsigned(seen.reset),
                         unsigned(recovered));
            if(!recovered||attempt==attempts){
                ms_error("GRAPHICS BANK INFLATE");
                return false;
            }
            s.packed_retries.fetch_add(1,std::memory_order_relaxed);
        }
        s.packed_banks.fetch_add(1,std::memory_order_relaxed);
        s.packed_bytes.fetch_add(bank.stream,std::memory_order_relaxed);
        count_strip(file,bytes);
        s.packed_ms.fetch_add(ms_core->millis()-began,std::memory_order_relaxed);
    }else if(!ms_file.graphics(file,at,bytes)){
        if(ms_running.load())ms_core->log("MS RAW FAIL file=%08X ramg=%06X bytes=%u st=%u",file,at,bytes,ms_file.graphics_status());
        return false;
    }
    return check_copy(file,at,bytes);
}
static_assert(mslug::ObjectDma::batch_limit==mslug::FileChannel::batch_limit);
// Several packed banks in one E6 exchange (ObjectDma::step groups banks of one class). A failed
// stream is retried from where the launcher stopped, with the same recovery as direct().
bool direct_batch(void*,const uint32_t* files,const uint32_t* ats,const unsigned* bytes,unsigned n,unsigned& done){
    auto& s=*state;
    done=0;
    mslug::FileChannel::PackedStream streams[mslug::FileChannel::batch_limit];
    unsigned zlib=0;
    for(unsigned i=0;i<n;++i){
        PackedBank bank;
        if(!ms_packed_bank(files[i],bank)||bank.bytes!=bytes[i]){
            ms_core->log("MS BATCH REFUSED file=%08X bytes=%u packedBytes=%u",files[i],bytes[i],ms_packed_bank(files[i],bank)?bank.bytes:0u);
            return false;
        }
        streams[i]={bank.packed,ats[i],bank.stored,bank.stream,bank.bytes};zlib+=bank.stream;
    }
    const uint32_t queued=ms_core->millis();
    CommandLock command(s);
    if(!ms_running.load())return false;
    const uint32_t began=ms_core->millis();
    s.worker_fifo_wait_ms.fetch_add(began-queued,std::memory_order_relaxed);
    constexpr unsigned attempts=3;
    for(unsigned attempt=1;;++attempt){
        unsigned now=0;
        const bool sent=ms_file.graphics_batch(streams+done,n-done,now);
        done+=now;
        if(sent&&s.commands.resync())break;
        // All streams arrived but the FIFO could not be resynchronised: send the last one again.
        if(sent)--done;
        if(!ms_running.load())return false;
        // The launcher's status carries the failed stream's index in its high nibble.
        const unsigned raw=ms_file.graphics_status(),status=raw>=254?raw:raw&15;
        mslug::FtCommands::Recovery seen;
        const bool recovered=s.commands.recover(seen,status>=2&&status!=255);
        ms_core->log("MS BANK RETRY try=%u st=%u/%u bank=%08X zlib=%u ramg=%06X cmd=%03X/%03X after=%03X/%03X reset=%u ok=%u",
                     attempt,status,done,files[done],streams[done].stream,ats[done],unsigned(seen.failed_read),
                     unsigned(seen.failed_write),unsigned(seen.read),unsigned(seen.write),unsigned(seen.reset),
                     unsigned(recovered));
        if(!recovered||attempt==attempts){
            ms_error("GRAPHICS BANK INFLATE");
            return false;
        }
        s.packed_retries.fetch_add(1,std::memory_order_relaxed);
    }
    s.packed_banks.fetch_add(n,std::memory_order_relaxed);
    s.packed_bytes.fetch_add(zlib,std::memory_order_relaxed);
    for(unsigned i=0;i<n;++i)count_strip(files[i],bytes[i]);
    s.packed_ms.fetch_add(ms_core->millis()-began,std::memory_order_relaxed);
    return check_copy(files[0],ats[0],bytes[0]);
}
bool direct_raw(void*,uint32_t file,uint32_t at,unsigned bytes){
    const uint32_t start=ms_core->millis();
    if(!ms_file.graphics(file,at,bytes)||!check_copy(file,at,bytes))return false;
    state->raw_cut_ms.fetch_add(ms_core->millis()-start,std::memory_order_relaxed);
    state->raw_cut_bytes.fetch_add(bytes,std::memory_order_relaxed);
    return true;
}
bool check_copy(uint32_t file,uint32_t at,unsigned bytes){
    uint32_t status=0;if(ms_core->link_read(0x5c,&status,1)!=ZM_OK)return false;
    if(status&(1u<<25)){
        ms_core->log("MS RAM_G overflow FT_STAT=%08X DAT=%08X RAM_G=%06X bytes=%u",status,file,at,bytes);
        ms_error("RAM_G SPI QUEUE OVERFLOW");return false;
    }return true;
}
// ---- USB loader ----
// MSLUG.DAT on the ESP's USB drive (usb_dat.cpp) gives a second graphics loader next to the Evo E6 one of the
// asset worker. Two tasks make a pipeline: the reader takes a bank from ObjectDma and reads its zlib stream from
// the drive (data_read of whole 512-byte sectors: a partial last sector costs FatFs one more USB command); the
// writer feeds it to BL616 exactly as the Z80 does for E6 — CMD_INFLATE, the stream, CMD_GETPTR to check where
// the output ended — under the same command FIFO and RAM_G locks. While BL616 inflates one bank the reader
// already reads the next. The first version inflated on the ESP (em_inflate) and wrote 32 KiB over LINK: on the
// board ~4 ms + ~10 ms of CPU1 per bank (592b309e), taken from the render; now the ESP copies only the ~5 KB
// of zlib bytes into RAM_CMD.
struct UsbLoader {
    static constexpr unsigned slots=ObjectDma::usb_limit;
    enum Mode : uint8_t {raw_slice,packed,refused};
    struct Slot {ObjectDma::UsbJob job;PackedBank bank{};Mode mode=raw_slice;bool read=false;uint8_t* input=nullptr;};
    Slot slot[slots];
    // 0 free, 1 being read, 2 ready for the writer, 3 being written. Only the reader takes a free slot, only the
    // writer frees one. Atomics, not a mutex: the firmware gives an app 16 mutexes and signals in all
    // (ModuleApp::kMaxSync) and Metal Slug already uses 15, so the loader has one signal, the reader's.
    std::atomic<uint8_t> state[slots]{};
    void* reader_signal=nullptr;
    unsigned input_bytes=0;
    std::atomic<bool> running{false};std::atomic<unsigned> live{0};
    // Per window (exchanged by ms_object_usb_window): banks (zlib streams), raw slices, zlib bytes, RAM_G bytes,
    // ms reading them, ms waiting for the command FIFO lock, ms of BL616 inflating (sending to fence).
    std::atomic<unsigned> banks{0},raw{0},wire{0},ramg{0},read_ms{0},inflate_kcyc{0},write_ms{0};
    char bench[136]{};
};
UsbLoader usb_loader;
void usb_wake(){if(usb_loader.reader_signal)ms_core->signal_give(usb_loader.reader_signal);}
// RAM_G over LINK in 4 KiB pieces under the RAM_G lock: BL616 (E6 of the Evo loader, the render's memory
// commands) does not write RAM_G meanwhile, and the render waits at most one piece.
bool usb_write(uint32_t at,const uint8_t* data,unsigned bytes){
    for(unsigned k=0;k<bytes;){
        const unsigned n=bytes-k>4096?4096:bytes-k;
        ms_core->mutex_lock(state->ramg_mutex);
        const bool ok=ms_core->ft_write(at+k,reinterpret_cast<const uint32_t*>(data+k),n/4)==ZM_OK;
        ms_core->mutex_unlock(state->ramg_mutex);
        if(!ok){ms_error("FT812 WRITE");return false;}
        k+=n;
    }
    return true;
}
constexpr unsigned usb_stack_bytes=8192;
// Stack use of the reader on the board (data_read runs the firmware's VFS/FatFs/USB code on it): the free part
// below its entry frame is painted at start; after 256 transfers the deepest overwritten word is logged once.
// 1 KiB at the top (frames above ours) and 1 KiB at the bottom stay unpainted. Board 592b309e: ~1.3 KiB.
struct StackProbe {
    uint32_t* low=nullptr;uint32_t* high=nullptr;
    static constexpr uint32_t mark=0xA5C3A5C3u;
    // sp: the task's stack pointer (register a1) in its entry function, near the top of the stack.
    void paint(uintptr_t sp){
        const uintptr_t top=sp&~uintptr_t(3);
        high=reinterpret_cast<uint32_t*>(top-1024);low=reinterpret_cast<uint32_t*>(top-usb_stack_bytes+1024);
        for(volatile uint32_t* p=low;p<high;++p)*p=mark;
    }
    // Bytes used below the painted top (the deepest overwritten word), at least.
    unsigned used()const{const volatile uint32_t* p=low;while(p<high&&*p==mark)++p;return unsigned(high-p)*4+1024;}
};
int usb_slot_in(uint8_t wanted,uint8_t next){
    auto& u=usb_loader;
    for(unsigned i=0;i<u.slots;++i){
        uint8_t expected=wanted;
        if(u.state[i].compare_exchange_strong(expected,next,std::memory_order_acq_rel))return int(i);
    }
    return -1;
}
void usb_slot_set(unsigned i,uint8_t value){usb_loader.state[i].store(value,std::memory_order_release);}
void usb_reader(void*){
    auto& u=usb_loader;
    uintptr_t sp;asm volatile("mov %0, a1":"=r"(sp));
    StackProbe probe;probe.paint(sp);
    unsigned transfers=0;bool reported=false;
    auto report=[&]{ms_core->log("MS USB stack: about %u of %u bytes used by the reader after %u transfers",probe.used(),usb_stack_bytes,transfers);};
    while(u.running.load(std::memory_order_acquire)&&ms_running.load()&&ms_usb_active()){
        if(!reported&&transfers>=256){reported=true;report();}
        // The drive also feeds the sound: a short PCM queue first, as on the Evo loader.
        if(!state->started.load(std::memory_order_acquire)||!ms_audio_graphics_ready()){ms_core->signal_wait(u.reader_signal,2);continue;}
        const int i=usb_slot_in(0,1);
        if(i<0){ms_core->signal_wait(u.reader_signal,10);continue;}
        auto& s=u.slot[i];
        if(!state->dma.usb_take(ms_audio_prefetch_ready(),state->transition_group>=2,s.job)){
            usb_slot_set(unsigned(i),0);ms_core->signal_wait(u.reader_signal,10);continue;
        }
        s.mode=UsbLoader::raw_slice;s.read=true;
        if(!s.job.raw&&ms_packed_bank(s.job.file,s.bank)&&s.bank.bytes==s.job.bytes){
            if(s.bank.stored>u.input_bytes){
                ms_core->log("MS USB bank %08X: stored %u over the buffer",unsigned(s.job.file),s.bank.stored);
                s.mode=UsbLoader::refused;
            }else{
                s.mode=UsbLoader::packed;
                const uint32_t began=ms_core->millis();
                s.read=ms_usb_read(s.bank.packed,s.input,s.bank.stored);
                u.read_ms.fetch_add(ms_core->millis()-began,std::memory_order_relaxed);
            }
        }
        usb_slot_set(unsigned(i),2);++transfers;
    }
    if(!reported)report();
    u.live.fetch_sub(1,std::memory_order_acq_rel);
}
// One zlib stream into RAM_G through BL616, as E6 does it: CMD_INFLATE, the stream, CMD_GETPTR; after the FIFO
// drains GETPTR's result (the last FIFO word) must be at + bytes. Holds the command FIFO lock and the RAM_G lock
// (BL616 writes RAM_G; the render's direct RAM_G writes wait) — the order E6 and the render take them.
// lock_ms: the wait for the FIFO lock.
bool usb_inflate(const uint8_t* stream,unsigned stream_bytes,uint32_t at,unsigned bytes,uint32_t file,unsigned& lock_ms){
    auto& st=*state;
    const uint32_t queued=ms_core->millis();
    while(st.submitting.load(std::memory_order_acquire)&&ms_running.load())ms_core->delay(1);
    CommandLock command(st);
    lock_ms=ms_core->millis()-queued;
    if(!ms_running.load())return false;
    ms_core->mutex_lock(st.ramg_mutex);
    const uint32_t head[]={0xffffff22u,at},tail[]={0xffffff23u,0xdeadbeefu};
    bool ok=st.commands.words(head,2)&&st.commands.words(reinterpret_cast<const uint32_t*>(stream),stream_bytes/4)&&
            st.commands.words(tail,2)&&st.commands.fence();
    uint32_t end=0;
    if(ok)ok=ms_core->ft_read(0x308000+((st.commands.write_offset()-4)&4095),&end)==ZM_OK&&end==at+bytes;
    bool recovered=true;
    if(!ok){
        mslug::FtCommands::Recovery seen;
        recovered=st.commands.recover(seen,true);
        ms_core->log("MS USB INFLATE FAIL bank=%08X zlib=%u ramg=%06X end=%06X cmd=%03X/%03X after=%03X/%03X ok=%u",
                     unsigned(file),stream_bytes,unsigned(at),unsigned(end),unsigned(seen.failed_read),unsigned(seen.failed_write),
                     unsigned(seen.read),unsigned(seen.write),unsigned(recovered));
    }
    ms_core->mutex_unlock(st.ramg_mutex);
    command.release();
    if(!recovered)ms_error("GRAPHICS BANK INFLATE");
    return ok;
}
bool usb_finish(UsbLoader::Slot& s){
    auto& u=usb_loader;
    const uint32_t file=s.job.file,at=s.job.ramg;const unsigned bytes=s.job.bytes;
    if(s.mode==UsbLoader::refused||!s.read)return false;
    if(s.mode==UsbLoader::packed){
        const uint32_t began=ms_core->millis();unsigned lock_ms=0;
        if(!usb_inflate(s.input,s.bank.stream,at,bytes,file,lock_ms))return false;
        u.inflate_kcyc.fetch_add(lock_ms,std::memory_order_relaxed);
        u.write_ms.fetch_add(ms_core->millis()-began-lock_ms,std::memory_order_relaxed);
        u.wire.fetch_add(s.bank.stream,std::memory_order_relaxed);u.banks.fetch_add(1,std::memory_order_relaxed);
        count_strip(file,bytes);
    }else{
        // A raw slice (rare: no zlib stream for it): read it in pieces of the input buffer and write RAM_G here.
        for(unsigned k=0;k<bytes;){
            const unsigned n=bytes-k<u.input_bytes?bytes-k:u.input_bytes;
            const uint32_t read_from=ms_core->millis();
            if(!ms_usb_read(file+k,s.input,n))return false;
            const uint32_t write_from=ms_core->millis();
            u.read_ms.fetch_add(write_from-read_from,std::memory_order_relaxed);
            if(!usb_write(at+k,s.input,n))return false;
            u.write_ms.fetch_add(ms_core->millis()-write_from,std::memory_order_relaxed);
            k+=n;
        }
        u.raw.fetch_add(1,std::memory_order_relaxed);
    }
    u.ramg.fetch_add(bytes,std::memory_order_relaxed);
    return check_copy(file,at,bytes);
}
void usb_writer(void*){
    auto& u=usb_loader;
    for(;;){
        const int i=usb_slot_in(2,3);
        if(i<0){
            // The reader is gone and nothing is left for us.
            if(u.live.load(std::memory_order_acquire)<2)break;
            // No signal of its own (see state): look again in 1 ms, ~0.5 % of CPU1 while idle.
            ms_core->delay(1);continue;
        }
        auto& s=u.slot[i];
        const bool okay=usb_finish(s);
        state->dma.usb_done(s.job,okay);
        usb_slot_set(unsigned(i),0);usb_wake();
        if(okay)ms_render_wake();
        else{ms_usb_disable("a graphics bank was not loaded");ms_assets.wake();}
    }
    u.live.fetch_sub(1,std::memory_order_acq_rel);
}
// One-off timing at start (RAM_G from 0x200000 is still unused): 16 banks from the boot list read from the
// drive (whole sectors) and inflated by BL616 into RAM_G; and 64 KiB read in four 16 KiB reads. Logged at start
// and again with the full statistics every 24 windows (the board's log ring loses the start).
void bench_usb(){
    auto& u=usb_loader;
    uint8_t* input=u.slot[0].input;
    unsigned n=0,stored=0,out=0,read_ms=0,inflate_ms=0;
    for(unsigned i=0;i<ms_boot_bank_count&&n<16;++i){
        PackedBank b;
        if(!ms_packed_bank(ms_boot_banks[i],b)||b.stored>u.input_bytes)continue;
        const uint32_t t0=ms_core->millis();
        if(!ms_usb_read(b.packed,input,b.stored))return;
        const uint32_t t1=ms_core->millis();unsigned lock_ms=0;
        if(!usb_inflate(input,b.stream,0x200000,b.bytes,ms_boot_banks[i],lock_ms)){ms_usb_disable("BL616 refused a stream from the USB copy");return;}
        inflate_ms+=ms_core->millis()-t1;read_ms+=t1-t0;stored+=b.stored;out+=b.bytes;++n;
    }
    if(!n){ms_core->log("MS USB BENCH no boot banks");return;}
    const uint32_t t0=ms_core->millis(),first=ms_boot_banks[0]&~32767u;
    bool big=true;
    for(unsigned k=0;k<4&&big;++k)big=ms_usb_read(first+k*16384,input,16384);
    const unsigned seq=ms_core->millis()-t0;
    std::snprintf(u.bench,sizeof u.bench,"MS USB BENCH %u banks %u B read/%u B out: read %u.%u BL616 inflate %u.%u ms/bank; 64K read %u ms%s",
                  n,stored/n,out/n,read_ms/n,read_ms*10/n%10,inflate_ms/n,inflate_ms*10/n%10,seq,big?"":" FAILED");
    ms_core->log("%s",u.bench);
}
bool usb_start(){
    auto& u=usb_loader;
    u.input_bytes=16384;   // a stored stream never crosses a 16 KiB Evo page (PackedBankIndex, StripIndex)
    bool memory=true;
    for(auto& s:u.slot)memory=(s.input=static_cast<uint8_t*>(ms_alloc(u.input_bytes)))&&memory;
    if(!u.reader_signal)u.reader_signal=ms_core->signal_create();
    auto release=[&u]{for(auto& s:u.slot){if(s.input)ms_core->free(s.input);s.input=nullptr;}};
    if(!memory){
        ms_core->log("MS USB loader: no memory for %u x %u bytes, the Evo loader does the graphics",u.slots,u.input_bytes);
        release();return false;
    }
    if(!u.reader_signal){
        ms_core->log("MS USB loader: no signal left (16 per app), the Evo loader does the graphics");
        release();return false;
    }
    bench_usb();
    if(!ms_usb_active()){release();return false;}
    for(auto& st:u.state)st.store(0,std::memory_order_relaxed);
    u.running.store(true,std::memory_order_release);u.live.store(2,std::memory_order_release);
    // Both on CPU1, stacks in PSRAM (neither writes the ESP's flash). The reader mostly waits in data_read: above
    // the render (4), so the next read starts at once. The writer copies the stream into RAM_CMD and waits for
    // BL616: below the render (2); the locks' priority inheritance lifts it while the render waits for them.
    if(ms_core->task_start(usb_writer,nullptr,usb_stack_bytes|ZM_TASK_STACK_PSRAM_FIRST,2,1)!=ZM_OK){
        u.running.store(false);u.live.store(0);release();
        ms_core->log("MS USB loader task refused, the Evo loader does the graphics");return false;
    }
    if(ms_core->task_start(usb_reader,nullptr,usb_stack_bytes|ZM_TASK_STACK_PSRAM_FIRST,4,1)!=ZM_OK){
        u.running.store(false);u.live.fetch_sub(1);
        while(u.live.load())ms_core->delay(1);
        release();
        ms_core->log("MS USB reader task refused, the Evo loader does the graphics");return false;
    }
    ms_core->log("MS USB loader: reader CPU1 prio 4, writer CPU1 prio 2 (BL616 inflate), buffers %u x %u bytes",u.slots,u.input_bytes);
    return true;
}
bool read(void*,uint32_t at,uint32_t* value){return ms_core->ft_read(at,value)==ZM_OK;}
bool write(void*,uint32_t at,const uint32_t* words,unsigned n){Wait wait;unsigned began=ms_core->millis();
    bool okay=ms_ft_write(at,words,n*4);state->metrics.tx_ms+=ms_core->millis()-began;++state->metrics.calls;return okay;}
bool palette_write(void* context,uint32_t at,const uint32_t* words,unsigned n){
    begin_ramg_write(context);
    // Неактивный банк палитр пишется тем же прямым путём, что и неактивный банк RAM_DL.
    return write(nullptr,at,words,n);
}
uint32_t now(void*){return ms_core->millis();}bool alive(void*){return ms_running.load();}
void yield(void*){Wait wait;ms_assets.wake();ms_core->delay(1);}
// Сборка-запись (MS_GFX_RECORD=1) для моделирования доставки графики на ПК: графика считается всегда
// готовой (на экране мусор, зато каждый кадр логики показан и ничего не ждёт), а после каждого кадра
// в журнал идут куски, которые появились в кадре и ушли из него: «MS GD такт +смещение/байты … -смещение».
#ifndef MS_GFX_RECORD
#define MS_GFX_RECORD 0
#endif
// Трассировка обмена с Evo (MS_LINK_TRACE=1, только для эмулятора: idf.py -D MS_LINK_TRACE=1 в отдельной папке
// сборки): каждый обмен загрузчика (MS LT), ожидание банков кадра (MS LF) и простой загрузчика, пока кадр ждёт (MS LI).
#ifndef MS_LINK_TRACE
#define MS_LINK_TRACE 0
#endif
// Кадр ждёт свои банки: загрузчик тогда не уступает ядро паузой delay(1) (ms_bank_wait_urgent).
std::atomic<uint32_t> trace_wait_began{0};   // мс+1 начала ожидания банков кадра; 0 — кадр не ждёт
std::atomic<char> trace_step_reason{0};      // почему загрузчик в последний раз не нашёл работы
void dma_trace(void*,char kind,unsigned n,bool current,uint32_t began,uint32_t ms){
    ms_core->log("MS LT %c %u %u %u %u",kind,unsigned(began),unsigned(ms),n,current?1u:0u);
}
#if MS_LEVEL_RECORD
// Запись для плана подкачки по уровню: каждая загрузка банка в RAM_G с тактом логики, положением в уровне
// (ms_level_position) и признаком «нужен готовящемуся кадру» (1) или заранее (0). «MS LD t p ключ c».
// Вызывается под замком ObjectDma, только из загрузчиков; журнал — строка на банк.
void record_load(void*,uint32_t file,bool current){
    ms_core->log("MS LD t=%u p=%08X %X %u",unsigned(ms_frames.load(std::memory_order_relaxed)),
                 unsigned(ms_level_position.load(std::memory_order_relaxed)),unsigned(file),unsigned(current));
}
#endif
void trace_wait_begin(){
    if(!trace_wait_began.load(std::memory_order_relaxed))trace_wait_began.store(ms_core->millis()+1,std::memory_order_relaxed);
}
void trace_wait_end(){
    const uint32_t began=trace_wait_began.exchange(0,std::memory_order_relaxed);
    if(MS_LINK_TRACE&&began)ms_core->log("MS LF %u %u",unsigned(began-1),unsigned(ms_core->millis()-(began-1)));
}
// A background strip the game has placed just off screen: queued like demand but not pinned to the frame.
void strip_hint(void*,uint32_t file,unsigned bytes){
    if(MS_GFX_RECORD)return;
    uint32_t at=0;
    if(state->dma.resident(file,bytes,at))return;
    if(state->dma.hint(file,bytes,64)==ObjectReady::pending)state->strip_hints.fetch_add(1,std::memory_order_relaxed);
}
ObjectReady source(void*,uint32_t file,unsigned bytes,uint32_t* at){
    if(MS_GFX_RECORD){*at=0;return ObjectReady::ready;}
    return state->dma.request(file,bytes,*at);
}
// Банки, которые подготовка кадра взяла из своего кэша вместо source(): одна блокировка на все.
bool touch_banks(void*,const mslug::BankUse* banks,unsigned count){return state->dma.touch(banks,count);}
#ifdef MS_VIDEO_VERIFY
// Эталон строит список по тому же снимку после новой подготовки. Его запросы банков и палитр находят
// то, что уже взял новый код (банк закреплён за кадром, палитра с тем же содержимым — тот же адрес).
// Кадр, на котором между двумя проходами пришёл банк (разный ObjectReady), не сравнивается.
// Вызовы рисования списка объектов так, как их считает ядро FT (scripts/ft_render_model.py, ft_rd_walk и
// ft_rd_exec): строка y — при vy <= 16y < vy + 16h, точки от ceil(vx/16), тексель (A*rel >> 4) + C по x и
// (E*rely >> 4) + F по y (B = D = 0), вне раскладки (BORDER) — прозрачно. У вызова — рамка видимых точек,
// адрес, шаг, палитра и хеши (номер столбца/строки экрана, тексель) по столбцам и строкам рамки — всё
// сворачивается в хеш вызова.
struct DrawCall {uint32_t base,palette,hx,hy;unsigned stride;int x0,y0,x1,y1;};
static uint32_t fnv(uint32_t h,uint32_t v){return (h^v)*16777619u;}
static int sext(uint32_t v,unsigned bits){return int(v<<(32-bits))>>(32-bits);}
static bool decode_draws(const uint32_t* dl,unsigned n,uint32_t* out,unsigned& count,unsigned capacity){
    struct Handle {uint32_t source=0;unsigned stride=0,lh=0,w=0,h=0;bool wrap=false;} hs[32];
    int T[6]={256,0,0,0,256,0};unsigned handle=0,cell=0,prim=0,vfmt=4;uint32_t palette=0;int trx=0,tr_y=0;
    count=0;
    for(unsigned i=0;i<n;++i){const uint32_t w=dl[i];
        if(i==0&&w==mslug::FtCommands::dlstart_code)continue;
        const unsigned kind=w>>30;
        if(kind==1||kind==2){
            if(prim!=1)continue;
            if(vfmt!=4||T[1]||T[3]||count==capacity)return false;
            int vx,vy;unsigned vh,vc;
            if(kind==1){vx=sext(w>>15&0x7fff,15);vy=sext(w&0x7fff,15);vh=handle;vc=cell;}
            else{vx=int(w>>21&511)*16;vy=int(w>>12&511)*16;vh=w>>7&31;vc=w&127;}
            vx+=trx;vy+=tr_y;
            const auto& h=hs[vh];
            if(h.wrap)return false;   // REPEAT не ждём
            const int w_px=h.w?int(h.w):2048,h_px=h.h?int(h.h):2048;
            int first=(vx+15)>>4,last=(vx+w_px*16+15)>>4,top=(vy+15)>>4,end=(vy+h_px*16+15)>>4;
            first=first<0?0:first;last=last>640?640:last;top=top<0?0:top;end=end>480?480:end;
            DrawCall d{h.source+vc*h.stride*h.lh,palette,2166136261u,2166136261u,h.stride,-1,-1,-1,-1};
            for(int x=first;x<last;++x){const int c=(((T[0]*(16*x-vx))>>4)+T[2])>>8;
                if(c<0||c>=int(h.stride))continue;
                if(d.x0<0){d.x0=x;}
                d.x1=x+1;d.hx=(d.hx^uint32_t(x<<16|c))*16777619u;}
            for(int y=top;y<end;++y){const int r=(((T[4]*(16*y-vy))>>4)+T[5])>>8;
                if(r<0||r>=int(h.lh))continue;
                if(d.y0<0){d.y0=y;}
                d.y1=y+1;d.hy=(d.hy^uint32_t(y<<16|r))*16777619u;}
            if(d.x0<0||d.y0<0)continue;   // ничего не рисует
            uint32_t hash=2166136261u;
            const uint32_t fields[]={d.base,d.palette,d.hx,d.hy,uint32_t(d.stride),uint32_t(d.x0),uint32_t(d.y0),uint32_t(d.x1),uint32_t(d.y1)};
            for(uint32_t v:fields)hash=fnv(hash,v);
            out[count++]=hash;
            continue;
        }
        auto& h=hs[handle];
        switch(w>>24){
        case 0x01:h.source=w&0x3fffff;break;
        case 0x05:handle=w&31;break;
        case 0x06:cell=w&127;break;
        case 0x07:h.stride=(h.stride&~1023u)|(w>>9&1023);h.lh=(h.lh&~511u)|(w&511);break;
        case 0x08:h.wrap=(w>>18&3)!=0;h.w=(h.w&~511u)|(w>>9&511);h.h=(h.h&~511u)|(w&511);break;
        case 0x15:case 0x16:case 0x18:case 0x19:T[(w>>24)-0x15]=sext(w&0x1ffff,17);break;
        case 0x17:case 0x1a:T[(w>>24)-0x15]=sext(w&0xffffff,24);break;
        case 0x1f:prim=w&15;break;
        case 0x21:prim=0;break;
        case 0x27:vfmt=w&7;break;
        case 0x28:h.stride=(h.stride&1023u)|(w>>2&3)<<10;h.lh=(h.lh&511u)|(w&3)<<9;break;
        case 0x29:h.w=(h.w&511u)|(w>>2&3)<<9;h.h=(h.h&511u)|(w&3)<<9;break;
        case 0x2a:palette=w&0x3fffff;break;
        case 0x2b:trx=sext(w&0x1ffff,17);break;
        case 0x2c:tr_y=sext(w&0x1ffff,17);break;
        case 0x22:case 0x23:case 0x1d:case 0x1e:case 0x24:case 0x25:return false;   // SAVE/RESTORE, CALL…: не ждём
        default:break;
        }
    }
    return true;
}
// Сжатая запись против прежней у тех же прямоугольников: те же вызовы рисования в том же порядке, у каждого —
// те же точки экрана, тексели, адрес, шаг и палитра. Прежняя запись остаётся в dl_legacy для сверки с эталоном.
static uint32_t words_hash(const uint32_t* w,unsigned n){uint32_t h=2166136261u;for(unsigned i=0;i<n;++i)h=fnv(h,w[i]);return h;}
bool verify_compact(State& s,ObjectVideo& video){
    s.verify_legacy_words=0;
    unsigned n=0,m=0;const uint32_t* now=video.program_data(n);
    const uint32_t now_hash=words_hash(now,n);const unsigned compact_words=video.words();
    unsigned ca=0,cb=0;
    if(!decode_draws(now,n,s.draws_compact,ca,2048)){ms_core->log("MS VERIFY COMPACT DECODE n=%u",n);return false;}
    if(!video.rebuild(false)){video.rebuild(true);return true;}   // прежняя запись не поместилась в буфер
    s.verify_legacy_list=video.words();
    const uint32_t* old=video.program_data(m);std::memcpy(s.dl_legacy,old,m*4);s.verify_legacy_words=m;
    video.rebuild(true);
    unsigned k=0;const uint32_t* again=video.program_data(k);
    if(k!=n||words_hash(again,k)!=now_hash||video.words()!=compact_words){ms_core->log("MS VERIFY COMPACT NOT RESTORED");return false;}
    if(!decode_draws(s.dl_legacy,m,s.draws_legacy,cb,2048)){ms_core->log("MS VERIFY COMPACT DECODE m=%u",m);return false;}
    if(ca!=cb){ms_core->log("MS VERIFY COMPACT DRAWS %u/%u",ca,cb);return false;}
    for(unsigned i=0;i<ca;++i)if(s.draws_compact[i]!=s.draws_legacy[i]){
        ms_core->log("MS VERIFY COMPACT DRAW %u of %u words=%u/%u",i,ca,n,m);return false;}
    if(m>n)s.verify_saved+=m-n;
    if(++s.verify_compact%600==0)ms_core->log("MS VERIFY COMPACT frames=%u words saved=%u",s.verify_compact,s.verify_saved);
    return true;
}
// Картинка до cull(): у каждого пикселя — те же тексели с теми же палитрами в том же порядке (прямоугольники
// обоих перед cull; cull у обоих — один код). Строка r прямоугольника — строка данных source + r*stride.
bool same_picture(State& s,const VerifySpan* a,unsigned na,const VerifySpan* b,unsigned nb,unsigned& bad_x,unsigned& bad_y){
    for(unsigned top=0;top<224;top+=16){
        auto paint=[&](const VerifySpan* list,unsigned count,uint32_t* image){
            std::memset(image,0,sizeof s.band_new);
            for(unsigned k=0;k<count;++k){const auto& v=list[k];
                const unsigned y0=v.y>top?v.y:top,y1=unsigned(v.y+v.height)<top+16?unsigned(v.y+v.height):top+16;
                for(unsigned y=y0;y<y1;++y){
                    const unsigned r=y-v.y,row=v.step==1?r:v.step==-1?v.height-1u-r:0u;
                    uint32_t* line=image+(y-top)*320+v.x;
                    for(unsigned c=0;c<v.width;++c){
                        const uint32_t texel=v.source+row*v.stride+(v.mirror?v.width-1u-c:c);
                        line[c]=(line[c]*0x01000193u)^(texel*0x9E3779B1u)^(v.palette*0x85EBCA6Bu)^0x27D4EB2Du;
                    }
                }
            }
        };
        paint(a,na,s.band_new);
        paint(b,nb,s.band_ref);
        for(unsigned i=0;i<16*320;++i)if(s.band_new[i]!=s.band_ref[i]){bad_x=i%320;bad_y=top+i/320;return false;}
    }
    return true;
}
void verify_frame(State& s,const ObjectScene& scene,ObjectVideoIo io,ObjectReady ready,uint32_t hud){
    if(ready!=ObjectReady::ready&&!(ready==ObjectReady::pending&&s.video.built()))return;
    if(!verify_compact(s,s.video)){ms_error("VIDEO VERIFY COMPACT MISMATCH");return;}
    const auto ref=s.ref_video.prepare(scene,s.assets,ms_video_object_zoom(),io,hud);
    if(ref!=ready||s.ref_video.built()!=s.video.built()||!s.verify_legacy_words){++s.verify_skipped;return;}
    // С эталоном сверяется прежняя запись тех же прямоугольников (со сжатой её сверил verify_compact).
    unsigned m=0;
    const uint32_t* a=s.dl_legacy;const unsigned n=s.verify_legacy_words;const uint32_t* b=s.ref_video.program_data(m);
    unsigned at=0;while(at<n&&at<m&&a[at]==b[at])++at;
    const bool same=n==m&&at==n&&s.video.spans()==s.ref_video.spans()&&s.video.culled()==s.ref_video.culled()&&
                    s.verify_legacy_list==s.ref_video.words()&&s.video.pixels()==s.ref_video.pixels();
    auto progress=[&](){
        if(++s.verify_compared%600==0)ms_core->log("MS VERIFY compared=%u skipped=%u pictures=%u prog=%u",
                                                   s.verify_compared,s.verify_skipped,s.verify_pictures,s.verify_prog);
    };
    if(same){progress();return;}
    // Новый код дописал прямоугольники к предыдущим (joined) или взял строки с шагом (progressions):
    // список другой. Тогда сверяется картинка до cull().
    unsigned bad_x=0,bad_y=0;
    const bool other=s.video.joined()||s.video.progressions();
    if(other&&(s.video.verify_pressure||s.ref_video.verify_pressure)){++s.verify_skipped;return;}
    if(other&&same_picture(s,s.verify_new,s.video.verify_count,s.verify_ref,s.ref_video.verify_count,bad_x,bad_y)){
        ++s.verify_pictures;s.verify_prog+=s.video.progressions();progress();return;}
    if(s.verify_logged++<4)
        ms_core->log("MS VERIFY MISMATCH frame=%u words=%u/%u at=%u new=%08X ref=%08X spans=%u/%u culled=%u/%u pixels=%u/%u joined=%u prog=%u xy=%u/%u",
            s.frames,n,m,at,at<n?a[at]:0u,at<m?b[at]:0u,s.video.spans(),s.ref_video.spans(),s.video.culled(),s.ref_video.culled(),
            s.video.pixels(),s.ref_video.pixels(),s.video.joined(),s.video.progressions(),bad_x,bad_y);
    ms_error("VIDEO VERIFY MISMATCH");
}
// Сжатые спрайты (только сверка в эмуляторе): та же сцена, у каждого третьего спрайта сжатие по x и y
// уменьшено до значения, меняющегося от кадра к кадру. Отдельная пара ObjectVideo/эталон k21j (свои кэши),
// картинка до cull() сравнивается по точкам, сжатая запись — с прежней (verify_compact).
void verify_zoom(State& s,const ObjectScene& scene,ObjectVideoIo io,uint32_t hud){
    if(!scene.count)return;
    std::memcpy(&s.zoom_scene,&scene,sizeof scene);
    // Сжатие держится 48 кадров: банки кусков, которые оно открывает, успевают загрузиться, и список строится.
    const unsigned f=s.frames/48;
    for(unsigned n=0;n<scene.count;++n){auto& p=s.zoom_scene.sprites[n];
        if((n+f)%3)continue;
        const unsigned zy=(f*37u+n*101u)&255u,zx=(f*5u+n*3u)&15u;
        if(zy<p.zoom_y)p.zoom_y=uint8_t(zy);
        if(zx<p.zoom_x)p.zoom_x=uint8_t(zx);
    }
    s.zoom_video.verify_spans=s.verify_new;s.zoom_ref.verify_spans=s.verify_ref;
    const auto ready=s.zoom_video.prepare(s.zoom_scene,s.assets,ms_video_object_zoom(),io,hud);
    // Пропуски видны в строке раз в 600 вызовов: кадр, где банки ещё грузятся и список не построен, не сверяется.
    if(++s.zoom_calls%600==0)ms_core->log("MS VERIFY ZOOM calls=%u compared=%u skipped=%u notready=%u",s.zoom_calls,
                                          s.zoom_compared,s.zoom_skipped,s.zoom_notready);
    const bool listed=ready==ObjectReady::ready||(ready==ObjectReady::pending&&s.zoom_video.built());
    if(!listed){++s.zoom_notready;return;}
    if(!verify_compact(s,s.zoom_video)){ms_error("VIDEO VERIFY ZOOM COMPACT MISMATCH");return;}
    const auto ref=s.zoom_ref.prepare(s.zoom_scene,s.assets,ms_video_object_zoom(),io,hud);
    if(ref!=ready||s.zoom_ref.built()!=s.zoom_video.built()||s.zoom_video.verify_pressure||s.zoom_ref.verify_pressure){++s.zoom_skipped;return;}
    unsigned bad_x=0,bad_y=0;
    if(!same_picture(s,s.verify_new,s.zoom_video.verify_count,s.verify_ref,s.zoom_ref.verify_count,bad_x,bad_y)){
        ms_core->log("MS VERIFY ZOOM MISMATCH frame=%u spans=%u/%u prog=%u xy=%u/%u",s.frames,s.zoom_video.spans(),
                     s.zoom_ref.spans(),s.zoom_video.progressions(),bad_x,bad_y);
        ms_error("VIDEO VERIFY ZOOM MISMATCH");return;
    }
    s.zoom_prog+=s.zoom_video.progressions();s.zoom_spans+=s.zoom_video.spans();s.zoom_ref_spans+=s.zoom_ref.spans();
    s.zoom_words+=s.zoom_video.words();s.zoom_legacy_words+=s.zoom_ref.words();   // новый список / эталон k21j
    if(++s.zoom_compared%300==0)ms_core->log("MS VERIFY ZOOM compared=%u skipped=%u prog=%u spans=%u/%u words=%u/%u",
        s.zoom_compared,s.zoom_skipped,s.zoom_prog,s.zoom_spans,s.zoom_ref_spans,s.zoom_words,s.zoom_legacy_words);
}
#endif
#ifdef MS_ZCOL_RECORD
// Сборка-регистратор (idf.py -D MS_ZCOL_RECORD=1): видимые столбцы со сжатием, которых нет в каталоге ZCOL,
// уходят в лог, каждый ключ один раз. «MS ZR n r x y p k m» — номер, ряды, сжатие x/y, фаза анимации,
// первое слово ключа (сверка с ключом, посчитанным на ПК), маска слотов тайлов; затем до 4 слов тайлов
// (SCB1 целиком) по слотам маски. Остальные слова — строки «MS ZC n» по 10. По ним k27/zcol_extend.py
// печёт столбцы и дописывает их в каталог DAT.
namespace zrec {
constexpr unsigned slots=8192,frame_line_limit=12;
uint32_t* seen=nullptr;
unsigned count=0,frame_lines=0,dropped=0,serial=0,full=0;
void miss(const mslug::ObjectSprite& s,unsigned phase,const mslug::ZoomColumnRecipe& r){
    if(!seen)return;
    const uint32_t tag=(r.key[0]^r.key[2])|1u;
    unsigned i=(tag*2654435761u)>>19;
    for(unsigned n=0;n<slots;++n,i=(i+1)&(slots-1)){
        if(seen[i]==tag)return;
        if(!seen[i])break;
    }
    if(count>=slots*7/8){++full;return;}
    const uint8_t* zoom=ms_video_object_zoom();
    uint32_t mask=0;
    const unsigned height=(s.rows<=32?s.rows:32)*16;
    for(unsigned line=0;line<height;++line)mask|=1u<<(mslug::zoom_column_sample(line,s.rows,s.zoom_y,zoom)>>4);
    uint32_t words[32];unsigned n=0;
    for(unsigned slot=0;slot<32;++slot)if(mask&(1u<<slot))words[n++]=s.tiles[slot];
    const unsigned lines=1+(n>4?(n-4+9)/10:0);
    // Не больше frame_line_limit строк за кадр: не записанный сейчас ключ не помечается и запишется позже.
    if(frame_lines+lines>frame_line_limit){++dropped;return;}
    seen[i]=tag;++count;frame_lines+=lines;
    const unsigned id=serial++;
    char text[128];int at=std::snprintf(text,sizeof text,"MS ZR %u r%u x%u y%u p%u k%08X m%08X",id,s.rows,s.zoom_x,s.zoom_y,
                                        phase&7,unsigned(r.key[0]),unsigned(mask));
    unsigned k=0;
    for(;k<n&&k<4;++k)at+=std::snprintf(text+at,sizeof text-at," %08X",unsigned(words[k]));
    ms_core->log("%s",text);
    while(k<n){
        at=std::snprintf(text,sizeof text,"MS ZC %u",id);
        for(unsigned j=0;j<10&&k<n;++j,++k)at+=std::snprintf(text+at,sizeof text-at," %08X",unsigned(words[k]));
        ms_core->log("%s",text);
    }
}
}  // namespace zrec
#endif
uint32_t record_previous[mslug::ObjectVideo::diag_slots];
bool record_has(const uint32_t* table,uint32_t key){
    unsigned i=((key-1)*2654435761u)>>21;
    for(unsigned n=0;n<mslug::ObjectVideo::diag_slots;++n,i=(i+1)&(mslug::ObjectVideo::diag_slots-1)){
        if(table[i]==key)return true;
        if(!table[i])return false;
    }
    return false;
}
void record_frame(const mslug::ObjectVideo& video){
    const uint32_t* keys=video.diag_keys();const uint16_t* sizes=video.diag_sizes();
    char line[132];int used=std::snprintf(line,sizeof line,"MS GD %u",unsigned(ms_frames.load(std::memory_order_relaxed)));
    const int head=used;bool any=false;
    auto put=[&](const char* text,int n){
        if(used+n>126){ms_core->log("%s",line);used=head;line[used]=0;}
        std::memcpy(line+used,text,size_t(n)+1);used+=n;any=true;
    };
    char item[24];
    for(unsigned i=0;i<mslug::ObjectVideo::diag_slots;++i)if(keys[i]&&!record_has(record_previous,keys[i]))
        put(item,std::snprintf(item,sizeof item," +%X/%X",unsigned(keys[i]-1),unsigned(sizes[i])));
    for(unsigned i=0;i<mslug::ObjectVideo::diag_slots;++i)if(record_previous[i]&&!record_has(keys,record_previous[i]))
        put(item,std::snprintf(item,sizeof item," -%X",unsigned(record_previous[i]-1)));
    if(used>head||!any)ms_core->log("%s",line);
    std::memcpy(record_previous,keys,sizeof record_previous);
}
const uint8_t* opacity(void*,uint32_t payload,unsigned stride,unsigned rows){return state->columns.opacity(payload,stride,rows);}
bool page(void*,bool bios,unsigned n,uint32_t* at){ObjectAssets::Range range{};
    if(!state->assets.range(state->assets.font_page_offset(bios,n),32768,range)){ms_error("OBJECT FONT RANGE");return false;}
    auto ready=state->dma.request(range.file,range.bytes,*at);*at+=range.offset;
    if(ready==ObjectReady::failed)ms_error("OBJECT FONT DMA FAILED");
    return ready==ObjectReady::ready;
}
bool empty(void*,bool bios,unsigned glyph){return state->assets.font_empty(bios,glyph);}
ObjectReady remember_book(State& s,uint32_t at,const uint8_t** out){
    auto status=s.cold->insert(at,s.book_epoch,s.hq.cold_bytes-at,out);
    if(status==ObjectReady::failed){
        ms_core->log("MS HQ invalid record DAT=%08X",s.hq.cold_at+at);ms_error("HQ MATERIAL RECORD");
    }
    return status;
}
ObjectReady cold_book(void*,uint32_t at,const uint8_t** out){
    auto& s=*state;
    if((at&1)||at>=s.hq.cold_bytes||s.hq.cold_bytes-at<2){ms_error("HQ MATERIAL OFFSET");return ObjectReady::failed;}
    if((*out=s.cold->find(at,s.book_epoch)))return ObjectReady::ready;
    const unsigned job=s.book_job.load(std::memory_order_acquire);
    if(job==3)return ObjectReady::failed;
    if(!job&&s.book_page==(at&~16383u)&&(s.book_valid&(1u<<((at>>12)&3))))
        return remember_book(s,at,out);
    s.book_wait=true;
    for(unsigned i=0;i<s.missing_count;++i)if(s.missing_books[i]==at)return ObjectReady::pending;
    if(s.missing_count<sizeof(s.missing_books)/sizeof(*s.missing_books))
        s.missing_books[s.missing_count++]=at;
    return ObjectReady::pending;
}
// Only CPU1 owns the record cache and this list. CPU0 fills one page at a time
// and checks audio headroom before each read. A replaced snapshot drops its list.
ObjectReady service_books(State& s){
    const unsigned job=s.book_job.load(std::memory_order_acquire);
    if(job==3)return ObjectReady::failed;
    if(job==1)return ObjectReady::pending;
    if(job==2){
        s.book_valid|=(1u<<s.book_end_line)-(1u<<s.book_first_line);
        s.book_job.store(0,std::memory_order_release);
        unsigned keep=0;
        for(unsigned i=0;i<s.missing_count;++i){
            const uint32_t at=s.missing_books[i];
            if((at&~16383u)!=s.book_page||!(s.book_valid&(1u<<((at>>12)&3)))){
                s.missing_books[keep++]=at;continue;
            }
            if(s.cold->find(at,s.book_epoch))continue;
            const uint8_t* record=nullptr;
            const auto status=remember_book(s,at,&record);
            if(status!=ObjectReady::ready){s.missing_count=0;return status;}
            ++s.batched_records;
        }
        s.missing_count=keep;
    }
    if(!s.missing_count)return ObjectReady::ready;
    s.book_request=s.missing_books[0];
    const uint32_t page=s.book_request&~16383u;
    if(s.book_page!=page){s.book_page=page;s.book_valid=0;}
    // The on-card cache fills 4 KiB lines. Each complete recipe fits within
    // one 2 KiB block. Transfer all requested lines in one contiguous E4.
    unsigned first=4,end=0;
    for(unsigned i=0;i<s.missing_count;++i){
        const auto at=s.missing_books[i];
        if((at&~16383u)!=page)continue;
        const unsigned line=(at>>12)&3;
        if(line<first)first=line;
        if(line+1>end)end=line+1;
    }
    s.book_first_line=first;s.book_end_line=end;
    const unsigned available=s.hq.cold_bytes-(page+4096*first),bytes=4096*(end-first);
    s.book_wire_bytes+=available<bytes?available:bytes;
    s.book_job.store(1,std::memory_order_release);ms_assets.wake();
    ++s.batched_pages;
    return ObjectReady::pending;
}
uint32_t live_color(const LivePalette& p,const uint8_t* recipes,unsigned i){
    return hq_argb8888(p.native,unsigned(recipes[2*i])|(unsigned(recipes[2*i+1])<<8));
}
bool live_palette(void*,const uint32_t* rgba,unsigned n,const uint32_t* native,
                  uint32_t record,unsigned from,uint32_t* at){
    auto& s=*state;
    if(!n||n>256)return false;
    uint32_t hash=2166136261u;
    for(unsigned i=0;i<n;++i)hash=(hash^rgba[i])*16777619u;
    for(unsigned i=0;i<s.palette_count;++i){
        const auto& p=s.hq_palettes[i];const auto& c=p.colors;
        if(c.hash!=hash||c.count!=n)continue;
        if(c.offset+n<=staged_colors){
            if(std::memcmp(s.hq_colors+c.offset,rgba,n*4))continue;
        }else if(p.record!=record||p.from!=from||p.native!=native){
            const auto* data=s.cold->find(p.record,s.book_epoch,false);
            if(!data)return false;
            unsigned k=0;while(k<n&&live_color(p,data+p.from,k)==rgba[k])++k;
            if(k<n)continue;
        }
        *at=s.bank_at+4*c.offset;return true;
    }
    if(s.palette_count==1024||n>hq_palette_bytes/4-s.palette_used)return false;
    const unsigned offset=s.palette_used;
    s.hq_palettes[s.palette_count++]={{hash,uint16_t(offset),uint16_t(n)},native,record,from};
    if(offset<staged_colors){const unsigned left=staged_colors-offset;
        std::memcpy(s.hq_colors+offset,rgba,4*(n<left?n:left));}
    s.palette_used+=n;*at=s.bank_at+offset*4;return true;
}
bool palette(void*,const uint32_t* rgba,unsigned n,uint32_t* at){auto& s=*state;
    if(!n||n>256)return false;
    uint32_t hash=2166136261u;
    for(unsigned i=0;i<n;++i){uint32_t c=rgba[i];uint16_t p=uint16_t(((c>>16)&0xf000)|((c>>12)&0xf00)|((c>>8)&0xf0)|((c>>4)&15));
        s.scratch[i]=p;hash=(hash^p)*16777619u;}
    for(unsigned i=0;i<s.palette_count;++i){const auto& p=s.palettes[i];
        if(p.hash==hash&&p.count==n&&!std::memcmp(s.colors+p.offset,s.scratch,n*2)){*at=s.bank_at+p.offset*2;++s.metrics.hits;return true;}}
    if(s.palette_count==128||n>palette_bytes/2-s.palette_used)return false;
    s.palettes[s.palette_count++]={hash,uint16_t(s.palette_used),uint16_t(n)};*at=s.bank_at+s.palette_used*2;
    std::memcpy(s.colors+s.palette_used,s.scratch,n*2);s.palette_used+=n;return true;
}
bool upload_palettes(State& s,FtUploadIo io){
    auto write_page=[&](unsigned offset,const uint32_t* data,unsigned bytes){
        if(!s.palette_shadow.update(io,s.bank_at+offset,data,bytes))return false;
        s.metrics.palette+=s.palette_shadow.bytes();s.metrics.hits+=s.palette_shadow.hits();
        return true;
    };
    if(!s.hq.info)return write_page(0,reinterpret_cast<const uint32_t*>(s.colors),s.palette_used*2);
    const unsigned staged=s.palette_used<staged_colors?s.palette_used:staged_colors;
    if(!write_page(0,s.hq_colors,staged*4))return false;
    // The snapshot and its material records stay pinned until after this upload.
    // Resolve by file offset since insertion can compact the record pool in prepare().
    constexpr unsigned page_words=FtUploadCache::page_bytes/4;
    static_assert(staged_colors%page_words==0);
    unsigned start=staged,used=0;
    for(unsigned i=0;start<s.palette_used&&i<s.palette_count;++i){
        const auto& p=s.hq_palettes[i];const auto& c=p.colors;
        if(c.offset+c.count<=staged)continue;
        const uint8_t* record=s.cold->find(p.record,s.book_epoch);
        if(!record)return false;
        const unsigned first=c.offset<staged?staged-c.offset:0;
        for(unsigned k=first;k<c.count;++k){
            s.cold->upload[used++]=live_color(p,record+p.from,k);
            if(used==page_words){
                if(!write_page(start*4,s.cold->upload,used*4))return false;
                start+=used;used=0;
            }
        }
    }
    return start+used==s.palette_used&&(!used||write_page(start*4,s.cold->upload,used*4));
}
void log_bank_wait(State& s){
    const uint32_t now=ms_core->millis();
    const uint32_t elapsed=now-s.wait_started_ms;
    if(elapsed<150||now-s.last_wait_log_ms<500)return;
    s.last_wait_log_ms=now;
    uint32_t files[4]{};
    const unsigned count=s.dma.pending_banks(files,4);
    if(!count)return;
    // q — banks queued for this frame / queued ahead / in flight; e6, e4, sd — loader calls/ms since the wait began.
    unsigned q[3];s.dma.queue_counts(q);
    const auto io=ms_file.statistics();const auto& w=s.wait_io;
    ms_core->log("MS SCENE BANKS waitMs=%u pending=%u q=%u/%u/%u e6=%u/%u e4=%u/%u sd=%u/%u at=%08X,%08X",
                 elapsed,count,q[0],q[1],q[2],io.gfx_calls-w.gfx_calls,io.gfx_ms-w.gfx_ms,io.read_calls-w.read_calls,
                 io.read_ms-w.read_ms,io.warm_calls-w.warm_calls,io.warm_ms-w.warm_ms,files[0],files[1]);
}
// The worker advances even when the renderer retries the same snapshot.
void stage_transition(State& s){
    const auto& plan=ms_transition_banks;
    const unsigned visible=s.visible_swaps.load(std::memory_order_acquire);
    if(!plan.demo_count||!visible)return;
    uint32_t entry=ms_scene_entry.load(std::memory_order_acquire);
    if((entry&7)==3&&!plan.common_count)entry=0;
    const uint32_t cue=entry?entry>>3:ms_attract_return.load(std::memory_order_acquire);
    const unsigned group=entry&7;
    const auto* scroll=group>=4?&plan.scroll.groups[group-4]:nullptr;
    const unsigned primary=scroll?scroll->count:group==0?plan.demo_count:group==1?plan.route_count:
                         group==2?plan.mission_count:plan.common_count;
    const auto* files=scroll?plan.scroll.files+scroll->first:
        plan.files+(group?plan.demo_count+plan.start_count:0)+(group==2?plan.route_count:0);
    // Once the intro banks have been admitted, use its remaining bus slots
    // for the first upcoming camera window. Live demand still wins each slot.
    const ScrollBanks::Group* next_scroll=nullptr;
    if(group==2||group==3){
        for(unsigned i=0;i<plan.scroll.count;++i){
            const auto& candidate=plan.scroll.groups[i];
            if(candidate.route==group&&(!next_scroll||candidate.begin_x<next_scroll->begin_x))
                next_scroll=&candidate;
        }
    }
    const unsigned count=primary+(next_scroll?next_scroll->count:0);
    auto bank_at=[&](unsigned i){
        return i<primary?files[i]:plan.scroll.files[next_scroll->first+i-primary];
    };
    if(cue!=s.return_cue||group!=s.transition_group){
        if(s.return_cue)s.dma.end_transition();
        if(cue&&scroll&&primary==2)s.dma.prioritize_transition_pair(files[0],files[1]);
        s.transition_group=group;s.return_cue=cue;s.return_cursor=0;s.hint_cursor=0;s.last_residency_check=0;s.return_sampled=false;
    }
    if(!cue&&s.start_cursor==plan.start_count&&
       (s.boot_cursor==ms_boot_bank_count||int32_t(visible-s.next_boot_swap)<0))return;
    if(!ms_audio_prefetch_ready()||ms_file.pending())return;
    if(!cue){
        if(s.start_cursor<plan.start_count){
            if(s.dma.prefetch(plan.files[plan.demo_count+s.start_cursor],plan.bank_bytes,true,true))++s.start_cursor;
        }else if(s.dma.prefetch(ms_boot_banks[s.boot_cursor],plan.bank_bytes,false,true)){
            ++s.boot_cursor;
            // Spare work must yield to actual output, including the first
            // frame after Start where logic and music both need the Evo bus.
            s.next_boot_swap=visible+8;
        }
        return;
    }
    // Keep just the next four pairs of Evo pages warm so the rolling SD
    // cache retains them until the uncompressed RAM_G transfer is issued.
    const unsigned elapsed=(ms_frames.load(std::memory_order_relaxed)-cue)&(entry?0x1fffffffu:UINT32_MAX);
    const unsigned due=!group&&elapsed<2*AttractReturn::threshold?count-plan.follow_count:count;
    const unsigned horizon=s.return_cursor+4<due?s.return_cursor+4:due;
    if(s.hint_cursor<horizon){
        SceneHints pages;
        unsigned next=s.hint_cursor;
        while(next<horizon&&pages.packet[0]<captured_hint_limit){
            const uint32_t file=bank_at(next++);
            uint32_t ramg;
            if(s.dma.resident(file,plan.bank_bytes,ramg))continue;
            pages.add(file,plan.bank_bytes,captured_hint_limit);
        }
        if(pages.send())s.hint_cursor=next;
    }
    // Demand may outrank any lease. Recheck previously admitted banks while
    // the outgoing demo is fading, before the title snapshot can request them.
    if((group||(elapsed>=2*AttractReturn::threshold&&elapsed<2*AttractReturn::threshold+215))&&
       elapsed-s.last_residency_check>=12){
        s.last_residency_check=elapsed;
        for(unsigned i=0;i<s.return_cursor;++i){
            uint32_t target;
            if(!s.dma.resident(bank_at(i),plan.bank_bytes,target)&&
               s.dma.prefetch_transition(bank_at(i),plan.bank_bytes))break;
        }
    }
    if(s.return_cursor<due&&s.dma.prefetch_transition(bank_at(s.return_cursor),plan.bank_bytes))
        ++s.return_cursor;
    const unsigned audit=scroll?48:!group?AttractReturn::audit_ticks:group==2?250:390;
    if(!s.return_sampled&&elapsed>=audit&&(!scroll||s.last_residency_check==elapsed)){
        unsigned ready=0;uint32_t ramg;
        for(unsigned i=0;i<primary;++i)ready+=s.dma.resident(files[i],plan.bank_bytes,ramg);
        if(scroll&&ready<primary)return;
        if(group)ms_core->log("MS ENTRY group=%u cue=%u elapsedTicks=%u accepted=%u resident=%u/%u",group,cue,elapsed,s.return_cursor<primary?s.return_cursor:primary,ready,primary);
        else ms_core->log("MS RETURN cue=%u elapsedTicks=%u accepted=%u resident=%u/%u",cue,elapsed,s.return_cursor,ready,count);
        s.return_sampled=true;
    }
}
void prefetch_scene_banks(State& s){
    // First completed game swap releases the loader's RAM_G reservation.
    // This optional plan uses the normal worker and the single spare bank
    // queue. Live demand can still reclaim space from the plan.
    if(!s.retired_frames||s.next_scene_bank==ms_scene_bank_plan.count)return;
    const uint32_t now=ms_core->millis();
    if(now-s.last_scene_prefetch_ms<64||ms_file.pending()||!ms_audio_prefetch_ready())return;
    s.last_scene_prefetch_ms=now;
    const uint32_t file=ms_scene_bank_plan.files[s.next_scene_bank];
    if(!s.dma.prefetch_scene(file,SceneBankPlan::bank_bytes))return;
    ++s.next_scene_bank;
    ms_core->log("MS SCENE PLAN file=%08X accepted=%u/%u",file,s.next_scene_bank,ms_scene_bank_plan.count);
}
// ---- Level prefetch plan ----
// level_plan_data.h (level_plan.py from MS_LEVEL_RECORD runs): per BIOS mode and mission, the banks a recorded
// run first used at a camera X, sorted. Each shown frame the banks the plan gives for the next level_lead pixels
// ahead of the camera are queued as captured hints — below this frame's demand, up to MS_CAPTURED_QUEUE at once,
// reclaiming only banks not shown for ~2 s. Scene entries need 6–14 new banks at once; one frame of lookahead
// loaded them while the frames waited 150–420 ms (emulator k23yp). The plan is used only with the DAT it was
// recorded on (NGPU section CRC).
#ifndef MS_LEVEL_LEAD
#define MS_LEVEL_LEAD 160
#endif
bool level_plan_on=false;
std::atomic<unsigned> level_queued{0},level_capacity{0};
void prefetch_level_banks(State& s){
    if(!level_plan_on||!s.retired_frames||!ms_audio_prefetch_ready())return;
    const uint32_t position=ms_level_position.load(std::memory_order_relaxed),mode=position>>30;
    if(mode!=1&&mode!=2)return;
    const uint32_t group=((mode<<3)|((position>>27)&7))<<16,x=position&0xffff;
    const uint32_t from=group|x,to=group|(x+MS_LEVEL_LEAD>0xffff?0xffffu:x+MS_LEVEL_LEAD);
    const auto& e=level_plan_data::entries;
    constexpr unsigned n=sizeof e/sizeof e[0];
    unsigned lo=0,hi=n;
    while(lo<hi){const unsigned m=(lo+hi)/2;if(e[m][0]<=from)lo=m+1;else hi=m;}
    for(unsigned i=lo,looked=0;i<n&&e[i][0]<=to&&looked<32;++i,++looked){
        PackedBank bank;uint32_t ramg;
        const uint32_t key=e[i][1];
        if(!ms_packed_bank(key,bank)||s.dma.resident(key,bank.bytes,ramg))continue;
        // Already queued: acquire() finds it and answers pending, nothing new is queued.
        if(!s.dma.prefetch_captured(key,bank.bytes)){level_capacity.fetch_add(1,std::memory_order_relaxed);return;}
        level_queued.fetch_add(1,std::memory_order_relaxed);
    }
}
void prefetch_demo_banks(State& s){
    if(!s.active_columns||!s.retired_frames||!ms_demo_bank_plan.count)return;
    const uint32_t cue=ms_demo_bank_cue.load(std::memory_order_acquire);
    if(cue!=s.demo_cue){
        if(s.demo_cue)ms_core->log("MS DEMO RESULT tick=%u queued=%u evoHint=%u fileBusy=%u audioBusy=%u dmaBusy=%u",
                                  s.demo_cue,s.demo_queued,unsigned(s.demo_evo_hint),
                                  s.demo_file_busy,s.demo_audio_busy,s.demo_dma_busy);
        s.demo_cue=cue;
        s.demo_queued=s.demo_file_busy=s.demo_audio_busy=s.demo_dma_busy=0;
        s.demo_evo_hint=false;
    }
    const uint32_t tick=ms_frames.load(std::memory_order_relaxed);
    const unsigned index=s.demo_queue.next(ms_demo_bank_plan,cue,tick);
    if(index==ms_demo_bank_plan.count)return;
    if(ms_file.pending()){++s.demo_file_busy;return;}
    if(!ms_audio_prefetch_ready()){++s.demo_audio_busy;return;}
    const uint32_t file=s.demo_files[index];
    if(ms_demo_bank_cue.load(std::memory_order_acquire)!=cue)return;
    // If there is no spare slot, use the captured successor policy. It can
    // reuse a same-size bank after eight retired generations without touching pins.
    if(!s.dma.prefetch(file,DemoBankPlan::bank_bytes,true)&&
       !s.dma.prefetch_captured(file,DemoBankPlan::bank_bytes)){
        ++s.demo_dma_busy;
        // A warm-only packet uses Evo RAM even while all RAM_G slots are busy.
        // Submit as a single idle-I/O hint so later demo banks keep their order.
        if(!s.demo_evo_hint){
            SceneHints hints;
            for(unsigned n=index;n<ms_demo_bank_plan.count;++n){
                const uint32_t file=s.demo_files[n];
                const uint32_t packed=packed_warm_page(nullptr,file,DemoBankPlan::bank_bytes);
                hints.add(packed?packed:file,packed?16384:DemoBankPlan::bank_bytes,DemoBankPlan::limit);
            }
            if(ms_demo_bank_cue.load(std::memory_order_acquire)==cue&&hints.send()){
                s.demo_evo_hint=true;
                ms_core->log("MS DEMO EVO first=%08X banks=%u",file,unsigned(hints.packet[0]));
            }
        }
        return;
    }
    s.demo_queue.accepted();
    ++s.demo_queued;
    ms_core->log("MS DEMO PLAN file=%08X queued=%u/%u leadTicks=%u",file,index+1,
                 ms_demo_bank_plan.count,ms_demo_bank_plan.banks[index].lead_ticks-(tick-cue));
}
void send_hints(const SceneHints& hints,bool captured=false){
    auto& s=*state;
    if(!hints.packet[0]||!ms_audio_prefetch_ready())return;
    // Место в RAM_G занимается сразу, без пакета Evo: сначала свободное, иначе вместо банка, которого
    // давно нет на экране (как у снимка-преемника). Раньше прогноз брал только свободное место, а его
    // в игре не бывает (84 банка заняты через ~20 с), и графика въезжающих спрайтов грузилась лишь
    // по требованию кадра — кадр ждал её ~19 мс на банк (Evo и карта) и пропускался.
    SceneHints evo_only;
    for(unsigned n=0;n<hints.packet[0];++n){
        const uint8_t* row=hints.packet+1+n*6;
        const uint32_t file=row[0]|uint32_t(row[1])<<8|uint32_t(row[2])<<16|uint32_t(row[3])<<24;
        const unsigned bytes=unsigned(row[5])<<8;
        if(captured){if(s.dma.prefetch_captured(file,bytes))continue;}
        else if(s.dma.prefetch(file,bytes)||s.dma.prefetch_captured(file,bytes))continue;
        const uint32_t packed=packed_warm_page(nullptr,file,bytes);
        evo_only.add(packed?packed:file,packed?16384:bytes,captured?captured_hint_limit:hint_limit);
    }
    // Evo has one hint packet. Let the demo warm finish during its short
    // window. Demand and audio continue to use their existing paths.
    const uint32_t elapsed=ms_core->millis()-s.last_hint_ms;
    if(elapsed<96||(!captured&&ms_file.pending()))return;
    if(s.demo_evo_hint&&s.demo_cue==ms_demo_bank_cue.load(std::memory_order_acquire))return;
    if(elapsed<500&&captured==s.previous_hint_captured&&
       !std::memcmp(hints.packet,s.previous_hint.packet,hints.size()))return;
    if((!evo_only.packet[0]||!ms_file.pending())&&evo_only.send()){
        s.previous_hint=hints;s.previous_hint_captured=captured;s.last_hint_ms=ms_core->millis();
    }
}
void predict(const ObjectScene& scene){
    auto& s=*state;const uint32_t now=ms_core->millis();
    if(now-s.last_prediction_ms<32||!ms_audio_prefetch_ready())return;
    s.last_prediction_ms=now;
    SceneHints hints;
    // Куски одного столбца и соседних столбцов лежат в одних банках, а resident() каждый раз берёт блокировку
    // загрузчика (вызов прошивки): каждый банк проверяется один раз за проход. Подсказки те же — hints.add
    // и так пропускает повтор банка.
    uint32_t checked[64]{};
    auto queue=[&](const ObjectAssets::Range& range){
        const uint32_t key=range.file+1;
        for(unsigned n=0,i=((range.file>>9)*2654435761u)>>26;n<64;++n,i=(i+1)&63){
            if(checked[i]==key)return;
            if(!checked[i]){checked[i]=key;break;}
        }
        uint32_t at=0;
        if(!s.dma.resident(range.file,range.bytes,at))hints.add(range.file,range.bytes);
    };
    for(unsigned i=0;i<scene.count&&hints.packet[0]<hint_limit;++i){const auto& sprite=scene.sprites[i];
        // Sources entering either viewport edge and the next auto-animation
        // phase are ready before they are needed. No graphics catalogue I/O.
        bool entering=(sprite.x>=312&&sprite.x<376)||(sprite.x<8&&sprite.x+sprite.zoom_x+1>-56);
        bool visible=sprite.x<312&&sprite.x+sprite.zoom_x+1>8;
        if(!entering&&!visible)continue;
        unsigned phase=(scene.animation+(entering?0:1))&7;
        if(s.hq.info){
            // Visible static columns have already resolved this exact texture
            // and palette for the submitted frame. Edge entrants still prefetch.
            if(!entering&&!sprite.auto_animation)continue;
            ZoomColumnRecipe recipe{};
            if(const auto* col=s.video.hq_column(sprite,phase,ms_video_object_zoom(),s.hq,recipe)){
                for(unsigned k=0;k<col->count&&hints.packet[0]<hint_limit;++k){
                    const auto& p=s.hq.strips[col->first+k];
                    if(p.palette>=recipe.count)continue;
                    const unsigned top=(sprite.y+p.top-16)&511;
                    if(top>=224&&top+p.lines<=512)continue;
                    queue({s.hq.strip_at+(p.offset&~32767u),ObjectHq::bank,0});
                    const int pal=s.hq.color_id(scene.colors+16*recipe.palettes[p.palette]);
                    if(const auto* v=s.hq.variant(p.material,pal))
                        queue({s.hq.palette_at+(v->address()&~(s.hq.palette_page-1)),s.hq.palette_page,0});
                }
                continue;
            }
            for(unsigned row=0;row<32&&row<sprite.rows&&hints.packet[0]<hint_limit;++row){
                const uint32_t word=sprite.tiles[row],attr=word>>16;
                if(!entering&&!(attr&12))continue;
                unsigned id=((word&65535)|((attr<<12)&0xf0000))&0x1ffff;
                if(attr&8)id=(id&~7u)|phase;else if(attr&4)id=(id&~3u)|(phase&3);
                if(!s.hq.flags(0,id))continue;
                queue({s.hq.sprite_address(id)&~(ObjectHq::bank-1),ObjectHq::bank,0});
                if(hints.packet[0]<hint_limit){
                    const int pal=s.hq.color_id(scene.colors+16*(attr>>8));
                    if(const auto* v=s.hq.variant(s.hq.material(0,id),pal))
                        queue({s.hq.palette_at+(v->address()&~(s.hq.palette_page-1)),s.hq.palette_page,0});
                }
            }
            continue;
        }
        if(s.active_columns){
            ZoomColumnRecipe recipe{};
            if(const auto* entry=s.video.find_column(sprite,phase,ms_video_object_zoom(),*s.active_columns,recipe)){
                ObjectAssets::Range range;
                if(!(entry->flags()&ZoomColumnCatalog::transparent)&&s.active_columns->range(*entry,range))queue(range);
                continue;
            }
        }
        const auto* asset=s.video.column_source(sprite,s.assets);
        if(!asset&&s.assets.universal()){
            for(unsigned n=0;n<sprite.rows&&n<32&&hints.packet[0]<hint_limit;++n){unsigned word=sprite.tiles[n],attr=word>>16;if(visible&&!(attr&12))continue;
                unsigned code=((word&65535)|((attr<<12)&0xf0000))&0x1ffff;if(attr&8)code=(code&~7u)|phase;else if(attr&4)code=(code&~3u)|(phase&3);
                ObjectAssets::Range range{};bool used=false;if(s.assets.tile(code,range,used)&&used)queue(range);}
            continue;
        }
        if(!asset)continue;
        for(unsigned n=0;n<asset->count&&hints.packet[0]<hint_limit;++n){const auto& p=s.assets.part(asset->first+n);if(!(p.phases&(1u<<phase)))continue;
            if(visible&&(p.phases&(1u<<(scene.animation&7))))continue;
            ObjectAssets::Range range;if(s.assets.range(p.offset,p.bytes,range))queue(range);}
    }
    send_hints(hints);
}
}
bool ms_object_prepare(){
    if(state)return true;
    void* p=ms_alloc(sizeof(State));if(!p){ms_error("OBJECT GPU MEMORY");return false;}
    state=new(p) State();state->mutex=ms_core->mutex_create();state->ramg_mutex=ms_core->mutex_create();
    state->video.diag_table(MS_GFX_RECORD);
#ifdef MS_ZCOL_RECORD
    zrec::seen=static_cast<uint32_t*>(ms_alloc(zrec::slots*4));
    if(zrec::seen){std::memset(zrec::seen,0,zrec::slots*4);state->video.zcol_miss=zrec::miss;}
    ms_core->log("MS ZR start table=%u",zrec::seen?zrec::slots:0u);
#endif
    if(ms_hq_texture_at){
        void* memory=ms_alloc(sizeof(ColdStorage));
        if(!memory){ms_error("HQ MATERIAL CACHE MEMORY");return false;}
        state->cold=new(memory) ColdStorage;
        state->hq_colors=static_cast<uint32_t*>(ms_alloc(staged_colors*4));
        state->hq_palettes=static_cast<LivePalette*>(ms_alloc(sizeof(LivePalette)*1024));
        if(!state->hq_colors||!state->hq_palettes){ms_error("HQ PALETTE MEMORY");return false;}
    }else{
        state->colors=static_cast<uint16_t*>(ms_alloc(palette_bytes));
        if(!state->colors){ms_error("OBJECT PALETTE MEMORY");return false;}
    }
    if(ms_packed_bank_count)state->command_mutex=ms_core->mutex_create();
    if(!state->mutex||!state->ramg_mutex||(ms_packed_bank_count&&!state->command_mutex)){
        ms_error("OBJECT DMA MUTEX");return false;
    }
    ms_file.graphics_mutex(state->ramg_mutex);return true;
}
// One-off board timing of the E6 path at start, before the boot banks queue (RAM_G from 0x200000 is
// still unused). It splits a bank's ~7.5 ms: the exchange alone (a warm of an Evo page already
// cached), one 8 KiB bank with a short and with a long zlib stream, three short banks in one
// exchange, one 32 KiB bank. Per test: tenths of ms per exchange and the launcher counters.
static void bench_graphics(){
    auto& s=*state;
    PackedBank small{},large{},full{};bool have_small=false,have_large=false,have_full=false;
    const uint32_t from=ms_boot_bank_count?ms_boot_banks[0]&~32767u:0;
    // The shortest and the longest 8 KiB stream among the first 64 MiB of banks, and a 32 KiB bank.
    for(uint32_t file=from,n=0;n<8192;++n,file+=8192){
        PackedBank b;
        if(!ms_packed_bank(file,b))continue;
        if(b.bytes==8192){
            if(!have_small||b.stream<small.stream){small=b;have_small=true;}
            if(!have_large||b.stream>large.stream){large=b;have_large=true;}
        }else if(b.bytes==32768&&!have_full){full=b;have_full=true;}
    }
    if(!have_small||!have_large||!have_full){ms_core->log("MS BENCH banks missing %u%u%u",have_small,have_large,have_full);return;}
    CommandLock command(s);
    const PackedBank* chosen[3]={&small,&large,&full};
    for(const PackedBank* b:chosen)if(!ms_file.warm_graphics(b->packed&~16383u)){ms_core->log("MS BENCH warm failed");return;}
    using Stream=mslug::FileChannel::PackedStream;
    auto stream=[](const PackedBank& b,uint32_t ramg){return Stream{b.packed,ramg,b.stored,b.stream,b.bytes};};
    constexpr unsigned runs=16,tests=5;
    unsigned tenths[tests]{},counters[tests][3]{};
    for(unsigned test=0;test<tests;++test){
        const auto before=ms_file.statistics();const uint32_t began=ms_core->millis();
        for(unsigned i=0;i<runs;++i){
            bool ok=true;
            if(test==0)ok=ms_file.warm_graphics(small.packed&~16383u);
            else{
                Stream batch[3];unsigned n=1,done=0;
                if(test==1)batch[0]=stream(small,0x200000);
                else if(test==2)batch[0]=stream(large,0x200000);
                else if(test==3){n=3;for(unsigned k=0;k<3;++k)batch[k]=stream(small,0x200000+k*8192);}
                else batch[0]=stream(full,0x240000);
                ok=ms_file.graphics_batch(batch,n,done)&&s.commands.resync();
            }
            if(!ok){
                mslug::FtCommands::Recovery seen;s.commands.recover(seen,true);
                ms_core->log("MS BENCH test %u run %u failed status %u",test,i,unsigned(ms_file.graphics_status()));return;
            }
        }
        const auto after=ms_file.statistics();
        tenths[test]=(ms_core->millis()-began)*10/runs;
        counters[test][0]=(after.z_dma-before.z_dma)/runs;counters[test][1]=(after.z_space-before.z_space)/runs;
        counters[test][2]=(after.z_fill-before.z_fill)/runs;
    }
    ms_core->log("MS BENCH warm %u s1 %u l1 %u s3 %u f32 %u (0.1 ms); zlib s%u l%u f%u",tenths[0],tenths[1],tenths[2],tenths[3],tenths[4],
                 small.stream,large.stream,full.stream);
    ms_core->log("MS BENCH dma/sp/fill s1 %u/%u/%u l1 %u/%u/%u s3 %u/%u/%u f32 %u/%u/%u",counters[1][0],counters[1][1],counters[1][2],
                 counters[2][0],counters[2][1],counters[2][2],counters[3][0],counters[3][1],counters[3][2],counters[4][0],counters[4][1],counters[4][2]);
}
bool ms_object_open(){
    if(!ms_object_prepare())return false;
    auto& s=*state;
    VideoIo io{};io.allocate=allocate;io.deallocate=release;
    if(ms_hq_texture_at){
        s.hq_info=static_cast<uint8_t*>(ms_alloc(ObjectHq::info_bytes));
        if(!s.hq_info||!ms_read(ms_hq_info_at,s.hq_info,ObjectHq::info_bytes)){
            ms_error("HQ CELL DIRECTORY");return false;
        }
        uint32_t crc=~0u;
        for(unsigned i=0;i<ObjectHq::info_bytes;++i){
            crc^=s.hq_info[i];for(unsigned b=0;b<8;++b)crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));
        }
        if(~crc!=ms_hq_info_crc){ms_error("HQ CELL DIRECTORY CRC");return false;}
        s.hq={ms_hq_texture_at,s.hq_info};
        const auto& h=ms_hq_layout;
        auto& g=s.hq;
        // All records are word aligned. In this DAT the cold and resident
        // ranges together fit in 24 bits when addressed in halfwords.
        const uint32_t split=(h.cold_bytes+1)/2;
        const bool compact=uint64_t(split)+(uint64_t(h.hot_bytes)+1)/2<=0x1000000;
        const unsigned tail_bytes=h.metadata_bytes-ObjectHq::cells*4;
        s.hq_metadata=static_cast<uint8_t*>(ms_alloc(tail_bytes));
        if(!s.hq_metadata){ms_error("HQ INDEX MEMORY");return false;}
        uint32_t metadata_crc=0;
        constexpr unsigned n=ObjectHq::cells_per_page;
        static_assert(n<=staged_colors);
        for(unsigned first=0;first<ObjectHq::cells;first+=n){
            auto*& page=s.book_pages[first/n];
            page=static_cast<uint8_t*>(ms_alloc(n*(compact?3:4)));
            if(!page){ms_error("HQ CELL INDEX MEMORY");return false;}
            if(!ms_read(h.metadata_at+4*first,s.hq_colors,4*n)){ms_error("HQ CELL INDEX IO");return false;}
            metadata_crc=ms_crc32(reinterpret_cast<uint8_t*>(s.hq_colors),4*n,metadata_crc);
            if(compact){
                uint8_t* dst=page;
                for(unsigned k=0;k<n;++k){
                    const uint32_t token=s.hq_colors[k],offset=token&0x7fffffffu;
                    const unsigned limit=(token>>31)?h.hot_bytes:h.cold_bytes;
                    if((offset&1)||offset>=limit||limit-offset<2){ms_error("HQ CELL INDEX OFFSET");return false;}
                    const uint32_t half=offset/2+((token>>31)?split:0);
                    *dst++=uint8_t(half);*dst++=uint8_t(half>>8);*dst++=uint8_t(half>>16);
                }
            }else std::memcpy(page,s.hq_colors,4*n);
        }
        auto* tail=s.hq_metadata;
        if(!ms_read(h.metadata_at+ObjectHq::cells*4,tail,tail_bytes)){ms_error("HQ MATERIAL INDEX IO");return false;}
        if(ms_crc32(tail,tail_bytes,metadata_crc)!=h.crc){ms_error("HQ MATERIAL INDEX CRC");return false;}
        g.book_pages=s.book_pages;g.compact_books=compact;
        g.columns=reinterpret_cast<const ObjectHq::Column*>(tail);g.column_count=h.columns;
        g.strips=reinterpret_cast<const ObjectHq::Strip*>(g.columns+h.columns);g.strip_at=h.strip_at;
        g.colors=reinterpret_cast<const uint32_t*>(g.strips+h.parts);g.color_count=h.colors;
        g.variants=reinterpret_cast<const ObjectHq::Variant*>(g.colors+16*h.colors);g.variant_count=h.variants;
        g.hot=reinterpret_cast<const uint8_t*>(g.variants+h.variants);g.hot_bytes=h.hot_bytes;
        g.palette_at=h.palette_at;g.palette_bytes=h.palette_bytes;g.cold_at=h.cold_at;g.cold_bytes=h.cold_bytes;
        g.palette_page=h.palette_page;
        if(h.fix_index_bytes){
            s.fix_index=static_cast<uint8_t*>(ms_alloc(h.fix_index_bytes));
            if(s.fix_index&&(!ms_read(h.fix_index_at,s.fix_index,h.fix_index_bytes)||
               ms_crc32(s.fix_index,h.fix_index_bytes)!=h.fix_index_crc||
               !g.fix_objects.start(s.fix_index,h.fix_index_bytes,h.fix_at,h.fix_banks))){
                ms_error("FIX OBJECT INDEX");return false;
            }
        }
        if(h.sprite_index_bytes){
            s.sprite_index=ms_alloc(h.sprite_index_bytes);
            if(s.sprite_index){
                if(!ms_read(h.sprite_index_at,s.sprite_index,h.sprite_index_bytes)||
                   ms_crc32(static_cast<const uint8_t*>(s.sprite_index),h.sprite_index_bytes)!=h.sprite_index_crc||
                   !g.attach_sprite_atlas(s.sprite_index,h.sprite_pages,h.sprite_cells,h.sprite_banks,h.sprite_at)){
                    ms_error("HQ SPRITE BANK INDEX");return false;
                }
                ms_core->log("MS HQ sprite atlas cells=%u banks=%u index=%u",h.sprite_cells,h.sprite_banks,h.sprite_index_bytes);
            }else ms_core->log("MS HQ sprite atlas using original cells (index memory)");
        }
        for(unsigned i=0;i<h.columns;++i){const auto& col=g.columns[i];
            if(col.first>h.parts||col.count>h.parts-col.first){ms_error("HQ COLUMN INDEX");return false;}}
        for(unsigned i=0;i<h.parts;++i){const auto& p=g.strips[i];
            const unsigned rows=(p.top+p.lines)*35/16-p.top*35/16;
            if(!p.lines||p.top+p.lines>512||!p.width||p.width>32||rows>511||p.palette>15||
               (p.flags!=1&&p.flags!=5)||(p.edges&&2*((p.edges>>4)+(p.edges&15))>=p.width)||
               p.offset>h.strip_bytes||p.width*rows>h.strip_bytes-p.offset||
               p.width*rows>32768-(p.offset&32767)){ms_error("HQ STRIP BOUNDS");return false;}}
        for(unsigned i=0;i<h.variants;++i){const auto& v=g.variants[i];
            const unsigned at=v.address(),bytes=4*v.single_count();
            if(v.palette>=h.colors||at>=h.palette_bytes||(at&3)||bytes>h.palette_page-(at&(h.palette_page-1))){
                ms_error("HQ PALETTE INDEX");return false;}}
    }
    const auto& section=ms_sections[MS_HQ];
    if(!s.hq.info&&!s.assets.start({nullptr,read_asset},io,section.offset,section.bytes)){ms_error(s.assets.error());return false;}
    s.assets.set_split_banks(ms_packed_index());
    if(!s.hq.info&&ms_section_count>MS_ZCOL){
        const auto& columns=ms_sections[MS_ZCOL];
        if(s.columns.start({nullptr,read_asset},io,columns.offset,columns.bytes)){
            s.active_columns=&s.columns;
            if(s.columns.opacity_count())ms_core->log("MS OBJECT opacity=%u sources bytes=%u",s.columns.opacity_count(),s.columns.opacity_bytes());
        }
        else ms_core->log("MS ZCOL disabled %s",s.columns.error());
    }
    if(s.active_columns){
        for(unsigned i=0;i<ms_demo_bank_plan.count;++i){
            if(!s.active_columns->bank_file(ms_demo_bank_plan.banks[i].section_offset,s.demo_files[i])){
                ms_error("DAT DEMO PLAN BANK");return false;
            }
        }
    }
    for(unsigned i=0;!s.hq.info&&i<ms_scene_bank_plan.count;++i){
        const uint32_t file=ms_scene_bank_plan.files[i];
        ObjectAssets::Range range{};
        if(!s.assets.range(file-section.offset,SceneBankPlan::bank_bytes,range)||
           range.file!=file||range.offset||range.bytes!=SceneBankPlan::bank_bytes){
            ms_error("DAT SCENE PLAN BANK");return false;
        }
    }
    unsigned last=ms_section_count-1;uint32_t bytes=ms_sections[last].offset+ms_sections[last].bytes;
    if(s.hq.info)bytes=s.hq.cold_at;
    if(s.hq.fix_objects.count)bytes=ms_hq_layout.fix_at+ms_hq_layout.fix_banks*32768u;
    // Background strips are keyed by their stream offsets after the package.
    if(const auto* strips=ms_strip_index())if(strips->end()>bytes)bytes=strips->end();
    mslug::ObjectDmaIo dma_io{nullptr,lock,unlock,direct,wake,warm,packed_warm_page,direct_raw,direct_batch};
    if(MS_LINK_TRACE){dma_io.millis=now;dma_io.trace=dma_trace;}
#if MS_LEVEL_RECORD
    dma_io.loaded=record_load;
#endif
    if(!s.dma.start(dma_io,bytes,loader_end,s.hq.info?hq_palette_at:ms_texture_end,32768)||
       !s.commands.start({nullptr,read,write,now,yield,alive})){ms_error("OBJECT GPU START");return false;}
    {
        // Список кадра пишется прямо в неактивный банк RAM_DL: два физических банка по 8 КБ, REG_DLSWAP
        // меняет их ролями — ядро FT812 1.45+ в слоте 1 Tang (LINK ID «VDC4», VERSION 0x02vv012D+).
        // Через кольцо команд (разбор BL616) это стоило ~1,2 млн тактов CPU1 на кадр; другого пути нет.
        uint32_t slot_id[2]{};
        s.dual_dl=ms_core->link_read(0,slot_id,2)==ZM_OK&&slot_id[0]==0x56444334&&
                  (slot_id[1]>>24)==0x02&&(slot_id[1]&0xffff)>=0x012d;
        ms_core->log("MS GPU SLOT1 %08X %08X: frame list via RAM_DL banks",unsigned(slot_id[0]),unsigned(slot_id[1]));
        if(!s.dual_dl){ms_error("FT812 CORE 1.45+ REQUIRED");return false;}
    }
    if(!s.hq.info)bench_graphics();
    if(!s.hq.info&&ms_usb_active())usb_start();
    {
        constexpr unsigned entries=sizeof level_plan_data::entries/sizeof level_plan_data::entries[0]-1;
        level_plan_on=!s.hq.info&&entries&&level_plan_data::ngpu_crc==ms_sections[MS_HQ].crc;
        ms_core->log("MS LEVEL PLAN %s: %u entries, lead %u px, plan NGPU %08X, DAT NGPU %08X",level_plan_on?"on":"off",
                     entries,unsigned(MS_LEVEL_LEAD),unsigned(level_plan_data::ngpu_crc),unsigned(ms_sections[MS_HQ].crc));
    }
    if(s.hq.info){
        s.started.store(true,std::memory_order_release);
        ms_core->log("MS HQ 640x480 xBRZ6/Lanczos PALETTED8 ARGB8888 direct RAM_G");
        return true;
    }
    // Populate spare RAM_G during the hidden boot, in observed first-use
    // order. Foreground snapshots still win and may evict these entries.
    uint32_t first_column_bank=0;
    if(s.active_columns&&s.active_columns->first_bank(first_column_bank)&&s.dma.prefetch(first_column_bank,32768,true))
        ms_core->log("MS ZCOL bootBank=%08X",first_column_bank);
    // Preserve the normal eight free boot slots for first-frame discoveries.
    // Defer the least urgent original boot banks until the loader is gone.
    const auto& transition=ms_transition_banks;
    const unsigned budget=(ms_texture_end-loader_end)/transition.bank_bytes-(first_column_bank?1:0)-8;
    const unsigned recurring=transition.start_count?ms_scene_bank_plan.count:0;
    const unsigned available=budget-recurring;
    const unsigned start=transition.start_count<available?transition.start_count:available;
    const unsigned remaining=available-start;
    const unsigned prefix=transition.start_count&&ms_boot_bank_count>remaining?remaining:ms_boot_bank_count;
    for(;s.boot_cursor<prefix;++s.boot_cursor)s.dma.hint(ms_boot_banks[s.boot_cursor],transition.bank_bytes);
    for(;s.start_cursor<start;++s.start_cursor)
        s.dma.hint(transition.files[transition.demo_count+s.start_cursor],transition.bank_bytes,1,true);
    for(unsigned i=0;i<recurring;++i)s.dma.hint(ms_scene_bank_plan.files[i],transition.bank_bytes,1,true);
    s.started.store(true,std::memory_order_release);
    if(ms_boot_bank_count){ms_assets.wake();usb_wake();ms_core->log("MS OBJECT bootstrapBanks=%u bytes=%u",ms_boot_bank_count,32768*ms_boot_bank_count);}
    ms_core->log("MS OBJECT metadata=%u bytes resident; banks=32768 Evo page=16384; native P8/4444; BL616 matrix/HUD; core0 DMA core1 render",s.assets.metadata_bytes());
    return true;
}
bool ms_bank_wait_urgent(){return trace_wait_began.load(std::memory_order_relaxed)!=0;}
void ms_trace_idle(char kind,uint32_t began,uint32_t ms){
    if(ms&&trace_wait_began.load(std::memory_order_relaxed))
        ms_core->log("MS LI %c%c %u %u",kind,trace_step_reason.load(std::memory_order_relaxed),unsigned(began),unsigned(ms));
}
bool ms_object_step(){
    if(!state||!state->started.load(std::memory_order_acquire)){trace_step_reason.store('X',std::memory_order_relaxed);return false;}
    // A cold texture must not consume another uninterruptible SD/DMA slice
    // while the audio consumer is refilling its short hardware PCM queue.
    if(state->submitting.load(std::memory_order_acquire)){trace_step_reason.store('S',std::memory_order_relaxed);return false;}
    if(!ms_audio_graphics_ready()){trace_step_reason.store('A',std::memory_order_relaxed);return false;}
    if(state->book_job.load(std::memory_order_acquire)==1){
        auto& s=*state;const unsigned in_page=s.book_first_line*4096;
        const unsigned page=(s.book_request&~16383u)+in_page;
        const unsigned left=s.hq.cold_bytes-page,bytes=4096*(s.book_end_line-s.book_first_line);
        const unsigned n=left<bytes?left:bytes;
        const bool ok=ms_read(s.hq.cold_at+page,s.cold->input+in_page,n);
        if(!ok&&ms_running.load()){
            ms_core->log("MS HQ read failed DAT=%08X bytes=%u",s.hq.cold_at+page,n);
            ms_error("HQ MATERIAL PAGE IO");
        }
        if(ok)s.book_reads.fetch_add(1,std::memory_order_relaxed);
        s.book_job.store(ok?2:3,std::memory_order_release);return true;
    }
    if(!state->hq.info)stage_transition(*state);
    const bool pace=state->transition_group>=2;
    const bool stepped=state->dma.step(ms_audio_graphics_ready(80),ms_audio_prefetch_ready(),pace);
    trace_step_reason.store(stepped?'+':state->dma.idle_reason(),std::memory_order_relaxed);
    if(stepped)ms_render_wake();   // банк мог прийти: отрисовка не ждёт до конца своей паузы
    return stepped;
}
// Display delay: before the renderer prepares snapshot N, queue the banks snapshot N+1 will draw. A dry
// preparation (dependencies only) asks exactly for the parts the real one draws: column and row culling,
// zoom and phase included. It runs between frames only, never while a prepared frame is held.
bool lookahead(const ObjectScene& scene){
    auto& s=*state;
    if(s.held||s.hq.info||!ms_audio_prefetch_ready())return false;
    SceneHints hints;
    auto probe=[](void* context,uint32_t file,unsigned bytes,uint32_t* at){
        return static_cast<SceneHints*>(context)->probe(file,bytes,at);
    };
    auto dummy_palette=[](void*,const uint32_t*,unsigned,uint32_t* at){*at=palette_at;return true;};
    ObjectVideoIo io{&hints,probe,dummy_palette,15u,s.active_columns,
                     s.columns.opacity_count()?opacity:nullptr,true};
    io.strips=ms_strip_index();
    io.skip_unchanged=true;
    s.video.prepare(scene,s.assets,ms_video_object_zoom(),io,hud_at+s.bank*ObjectHud::bytes);
    if(hints.packet[0]){++s.lookahead_sends;s.lookahead_banks+=hints.packet[0];}
    send_hints(hints,true);
    return true;
}
bool ms_object_lookahead(const mslug::ObjectScene& scene){return state&&lookahead(scene);}
bool ms_object_thrashing(){return state&&state->dma.thrashing();}
bool ms_object_prefetch_next(const mslug::ObjectScene& scene){
    auto& s=*state;
    if(s.held)return false;   // подготовленный кадр ждёт банки: его список не перестраивать
    // The latest snapshot can queue a bounded RAM_G lookahead while the
    // current snapshot keeps its demand pins and display generation.
    SceneHints hints;
    auto probe=[](void* context,uint32_t file,unsigned bytes,uint32_t* at){
        return static_cast<SceneHints*>(context)->probe(file,bytes,at);
    };
    auto dummy_palette=[](void*,const uint32_t*,unsigned,uint32_t* at){*at=palette_at;return true;};
    const uint32_t hud=hud_at+s.bank*ObjectHud::bytes;
    ObjectVideoIo io{&hints,probe,dummy_palette,s.hq.info?16u:15u,s.active_columns,
                     s.columns.opacity_count()?opacity:nullptr,true};
    io.hq=s.hq.info?&s.hq:nullptr;
    io.strips=ms_strip_index();
    // For HQ a single dry pass checks the texture banks, cached materials,
    // exact live palette capacity and the DL. Only the render task uses these
    // palette workspaces, and every real preparation starts them from zero.
    if(io.hq){
        s.palette_count=s.palette_used=0;s.bank_at=hq_palette_at+s.bank*hq_palette_bytes;
        io.dependencies_only=false;io.live_palette=live_palette;
        io.cold_material=[](void*,uint32_t offset,const uint8_t** out){
            *out=state->cold->find(offset,state->book_epoch,false);
            return *out?ObjectReady::ready:ObjectReady::pending;
        };
    }
    const auto ready=s.video.prepare(scene,s.assets,ms_video_object_zoom(),io,hud);
    if(ready==ObjectReady::failed||ready==ObjectReady::capacity)return false;
    auto font=[](void* context,bool bios,unsigned page,uint32_t* at){
        ObjectAssets::Range range{};
        if(!state->assets.range(state->assets.font_page_offset(bios,page),32768,range))return false;
        if(static_cast<SceneHints*>(context)->probe(range.file,range.bytes,at)!=ObjectReady::ready)return false;
        *at+=range.offset;
        return true;
    };
    const bool fonts_ready=io.hq||s.hud.request_pages({&hints,font,empty},s.bank,hud,scene.fix,scene.bios_font);
    if(ready==ObjectReady::pending||!fonts_ready){send_hints(hints,true);return false;}
    // Only replace an in-flight frame after the successor passes the normal
    // DL capacity check. The worker may have evicted a bank since the probe.
    if(!io.hq){
        io.dependencies_only=false;
        const auto drawable=s.video.prepare(scene,s.assets,ms_video_object_zoom(),io,hud);
        if(drawable!=ObjectReady::ready){
            if(drawable==ObjectReady::pending)send_hints(hints,true);
            return false;
        }
    }
    s.dma.abandon_frame();
    s.pending=false;
    return true;
}
unsigned diag_part_sum,diag_part_bytes,diag_part_frames;
bool ms_object_frame(const mslug::ObjectScene& scene,bool retry){auto& s=*state;
    const bool retry_pending=retry&&s.pending;
    s.presented=s.pending=false;s.metrics.uploaded=s.metrics.copied=s.metrics.hits=s.metrics.misses=s.metrics.palette=s.metrics.words=s.metrics.dma=s.metrics.programs=0;
    bool swap_retired=false;
    // Observe a completed swap BEFORE requesting the next scene's sources.
    // Otherwise two displayed generations remain pinned while a pending
    // scene waits for their RAM_G. The loader can likewise block frame two:
    // its reservation is reclaimable after the FIRST game swap completes.
    auto poll_swap=[&](){
        if(s.retired_frames==s.frames)return true;
        uint32_t swap=0;if(!read(nullptr,0x302054,&swap)){ms_error("OBJECT SWAP STATUS");return false;}
        if(!swap){
            s.dma.retired();s.retired_frames=s.frames;swap_retired=true;
            if(!s.dma.expand(0)){ms_error("OBJECT LOADER RETIRE");return false;}
            s.visible_swaps.store(s.retired_frames,std::memory_order_release);
        }else if(ms_core->millis()-s.swap_submitted_at>2000){
            ms_error("OBJECT SWAP TIMEOUT");return false;
        }
        return true;
    };
    if(!poll_swap())return false;
    if(!s.hq.info){prefetch_level_banks(s);prefetch_demo_banks(s);prefetch_scene_banks(s);}
    // One immutable snapshot can wait on many banks. Keep its pins and let
    // the worker finish the batch before rebuilding spans and palettes.
    // Sample progress before preparation so a concurrent completion is visible.
    unsigned progress=retry_pending?s.waited_progress:s.dma.progress();
    if(!retry_pending)s.missing_count=0;
    if(s.hq.info){
        const auto books=service_books(s);
        if(books==ObjectReady::failed)return false;
        if(retry_pending&&s.book_wait&&books==ObjectReady::pending){s.pending=true;return true;}
        // Let the normal frame preparation report capacity for this snapshot.
    }
    if(!retry)s.held=false;
    bool reuse=false;
    if(retry_pending&&s.held){
        const unsigned loading=s.dma.frame_state();
        if(loading==1){s.pending=true;++s.metrics.phases[8];log_bank_wait(s);return true;}
        s.held=false;
        // Все банки пришли: список уже построен, сразу к выводу. Сбой передачи (2) — обычная
        // подготовка заново, она и сообщит ошибку.
        if(!loading){s.video.loaded();reuse=true;++s.held_frames;}
    }
    if(!reuse&&retry_pending&&!s.book_wait&&!s.dma.retry_frame(progress,swap_retired)){
        s.waited_progress=progress;
        s.pending=true;
        ++s.metrics.phases[8];
        log_bank_wait(s);
        return true;
    }
    if(!reuse){
        s.dma.begin_frame(retry);
        if(!retry)++s.book_epoch;
        s.book_wait=false;s.palette_count=s.palette_used=0;
        s.bank_at=s.hq.info?hq_palette_at+s.bank*hq_palette_bytes:palette_at+s.bank*palette_bytes;
    }
    auto wait_for_sources=[&](){
        ++s.metrics.misses;
        s.waited_progress=progress;
        s.pending=s.book_wait||s.frames!=s.retired_frames||s.dma.waiting_for_frame();
        if(!s.pending&&s.frames&&s.hq.info&&s.dma.blocked_by_display()&&ms_park_canvas()){
            s.dma.display_parked();
            ++s.parked_transitions;
            s.pending=true;
        }
        if(!s.pending)s.dma.abandon_frame();
        else if(!retry_pending){s.wait_started_ms=ms_core->millis();s.wait_io=ms_file.statistics();trace_wait_begin();}
        else log_bank_wait(s);
        return ms_running.load();
    };
    uint32_t began=0;
    if(!reuse){
    ++s.metrics.phases[9];
    render_pmu::begin();
    mslug::ObjectVideoIo video_io{nullptr,source,palette,s.hq.info?16u:15u,s.active_columns,s.columns.opacity_count()?opacity:nullptr,false,s.hq.info?&s.hq:nullptr,cold_book,live_palette};
    video_io.build_while_loading=!s.hq.info&&!MS_GFX_RECORD;
    video_io.strips=ms_strip_index();video_io.hint=strip_hint;
    if(!MS_GFX_RECORD)video_io.touch=touch_banks;
#ifdef MS_VIDEO_VERIFY
    s.video.verify_spans=s.verify_new;s.ref_video.verify_spans=s.verify_ref;
#endif
#ifdef MS_ZCOL_RECORD
    zrec::frame_lines=0;
#endif
    began=ms_cycles();auto ready=s.video.prepare(scene,s.assets,ms_video_object_zoom(),video_io,hud_at+s.bank*ObjectHud::bytes);
    s.metrics.phases[6]+=ms_cycles()-began;FRAME_ADD(0,ms_cycles()-began);
#ifdef MS_VIDEO_VERIFY
    verify_frame(s,scene,video_io,ready,hud_at+s.bank*ObjectHud::bytes);
    if(ready==ObjectReady::ready||(ready==ObjectReady::pending&&s.video.built()))verify_zoom(s,scene,video_io,hud_at+s.bank*ObjectHud::bytes);
#endif
    render_pmu::end();
    if((ready==ObjectReady::ready||ready==ObjectReady::pending)&&s.video.words()>s.dl_max_words){
        s.dl_max_words=s.video.words();s.dl_max_spans=s.video.spans();s.video.word_mix(s.dl_max_mix);
        s.dl_max_prog=s.video.progressions();s.dl_max_points=s.video.points();}
    {const uint32_t now=ms_core->millis();
        if(now-s.dl_max_log_ms>=5000){
#ifdef MS_ZCOL_RECORD
            ms_core->log("MS ZR stat keys=%u dropped=%u full=%u",zrec::count,zrec::dropped,zrec::full);
#endif
            s.dl_max_log_ms=now;const unsigned* m=s.dl_max_mix;
            ms_core->log("MS DLMAX w=%u sp=%u s%u v%u p%u z%u o%u l%u m%u t%u h%u x%u g%u pt%u",s.dl_max_words,s.dl_max_spans,
                         m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],m[9],s.dl_max_prog,s.dl_max_points);
            s.dl_max_words=s.dl_max_spans=0;
        }
    }
    if(ready==ObjectReady::pending&&s.book_wait&&service_books(s)==ObjectReady::failed)return false;
    if(ready==ObjectReady::capacity){
        // Keep the current display and its RAM_G pins. This unpublished
        // snapshot owns no GPU commands and can release its pending banks.
        s.dma.abandon_frame();
        const uint32_t now=ms_core->millis();
        if(!s.last_capacity_log_ms||now-s.last_capacity_log_ms>=1000){
            s.last_capacity_log_ms=now;
            ms_core->log("MS OBJECT capacity logic=%u spans=%u words=%u: %s",ms_frames.load(),s.video.spans(),s.video.words(),s.video.error());
            const unsigned* m=s.video.first_mix();
            ms_core->log("MS DLW need=%u/%u at=%u s%u v%u p%u z%u o%u l%u m%u t%u h%u x%u g%u pt%u",s.video.first_pass_words(),
                         s.video.words(),s.video.first_over_at(),m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],m[9],
                         s.video.progressions(),s.video.points());
            const unsigned* o=s.video.origins();unsigned c[4];s.video.shapes(c);
            ms_core->log("MS DLC n%u pre%u hud%u cat%u zoom%u full%u shapes pt%u w1%u h1%u big%u",o[4],o[5],o[0],o[1],o[2],o[3],
                         c[0],c[1],c[2],c[3]);
        }
        return true;
    }
    if(ready==ObjectReady::failed){
        for(unsigned i=0;!s.hq.info&&i<scene.count;++i){const auto& p=scene.sprites[i];if(!s.assets.find(p.key)){
            ms_core->log("MS OBJECT missing key=%08X%08X%08X%08X col=%u rows=%u kind=%u context=%08X root=%u xy=%d/%u",p.key[0],p.key[1],p.key[2],p.key[3],p.column,p.rows,p.kind,p.context,p.root,p.x,p.y);break;}}
        ms_error(s.video.error());return false;
    }
    if(ready==ObjectReady::pending){
        // Enqueue changed font pages in parallel with the scene's sprites.
        // This stage only resolves addresses and never touches RAM_CMD.
        if(!s.hq.info)s.hud.request_pages({nullptr,page,empty},s.bank,hud_at+s.bank*ObjectHud::bytes,scene.fix,scene.bios_font);
        if(s.video.built()){
            // Список готов, банки в пути: ждём их, не трогая подготовленное.
            ++s.metrics.misses;s.waited_progress=progress;s.pending=s.held=true;
            if(!retry_pending){s.wait_started_ms=ms_core->millis();s.wait_io=ms_file.statistics();trace_wait_begin();}else log_bank_wait(s);
            return ms_running.load();
        }
        return wait_for_sources();
    }
    }
    trace_wait_end();
    // Bank selection alternates for HQ. A queued swap may still be scanning
    // the previous list, which owns the destination palette. Keep its data and
    // all demand pins intact until REG_DLSWAP reports the change complete.
    if(s.frames!=s.retired_frames){
        // The DL and its live palette recipes are complete. Returning this
        // immutable snapshot to the scheduler would rebuild both on retry.
        // No RAM_G or FIFO lock is held while the previous LINE swap drains.
        const uint32_t began_swap=ms_cycles();
        while(s.frames!=s.retired_frames){
            if(!ms_running.load()||!poll_swap())return false;
            if(s.frames!=s.retired_frames)ms_core->delay(1);
        }
        const uint32_t waited=ms_cycles()-began_swap;
        s.metrics.phases[0]+=waited;FRAME_ADD(1,waited);
        s.metrics.wait_cycles+=waited;
    }
    // Serialize actual HUD and palette writes with Evo DMA until the fence.
    // Cache hits can submit a display list while Evo fills another bank.
    const uint32_t fifo_queued=ms_core->millis();
    GPU_MARK(t_command);
    CommandLock command(s);
    FRAME_ADD(2,ms_cycles()-t_command);
    s.renderer_fifo_wait_ms+=ms_core->millis()-fifo_queued;
    {
        RamgLock ramg;
        began=ms_cycles();
        const bool hud_ready=s.hq.info||s.hud.update(s.commands,{&ramg,page,empty,begin_ramg_write},
            s.bank,hud_at+s.bank*ObjectHud::bytes,scene.fix,scene.bios_font,false);
        s.metrics.phases[7]+=ms_cycles()-began-ramg.wait_cycles;FRAME_ADD(3,ms_cycles()-began);
        if(!hud_ready){
            if(s.hud.pages_pending())return wait_for_sources();
            uint32_t rd=UINT32_MAX,wr=UINT32_MAX;
            read(nullptr,0x3020f8,&rd);read(nullptr,0x3020fc,&wr);
            ms_core->log("MS HUD failure src=%08X dst=%08X rd=%X wr=%X copies=%u clears=%u",
                         s.hud.last_source(),s.hud.last_destination(),rd,wr,s.hud.copies(),s.hud.zeroes());
            ms_error("OBJECT HUD COMMAND");return false;
        }
        s.metrics.hud_bytes=s.hud.copied_bytes();
        const auto hud_wait=ramg.wait_cycles;
        began=ms_cycles();
        {GPU_MARK(t_pal);
        if(s.palette_used&&!upload_palettes(s,{&ramg,palette_write})){
            ms_error("OBJECT PALETTE WRITE");return false;
        }
        GPU_ADD(11,t_pal);}
        if(ramg.held){
            // Raw-only DATs can overlap the following DL with a direct DMA.
            GPU_MARK(t_fence);
            if(!s.hq.info&&!s.commands.fence()){ms_error("OBJECT RAM_G FENCE");return false;}
            GPU_ADD(16,t_fence);
            ramg.release();
        }
        // В эмуляторе CCOUNT через блокирующий вызов бывает чуть меньше прежнего: отрицательное ожидание — ноль.
        s.metrics.phases[2]+=ms_cycles()-began-(ramg.wait_cycles-hud_wait);FRAME_ADD(4,ms_cycles()-began);
        FRAME_ADD(7,int32_t(ramg.wait_cycles)>0?ramg.wait_cycles:0u);
        s.metrics.uploaded=s.metrics.palette;
        // The producer lock also excludes external INFLATE. BL616 executes
        // the queued HUD, palettes and display list in order. LINE swap
        // fences the whole packet while the modified RAM_G is still locked.
        began=ms_cycles();
        if(!s.frames&&!ms_game_canvas()){ms_error("FT812 GAME CANVAS");return false;}
        {
            unsigned bytes=0;
            const uint32_t* dl=s.video.hq_display_list(bytes);
            // HUD шлёт свои копии в RAM_G через очередь команд: они должны лечь до смены банков.
            {GPU_MARK(t_fence);
            if(!s.hq.info&&!s.commands.fence()){ms_error("OBJECT HUD FENCE");return false;}
            GPU_ADD(16,t_fence);}
            // Нативный список пишется целиком (~0,5 мс на 1250 слов через очередь окна FT_BURST вместо
            // ~5 мс через RAM_CMD и разбор BL616): без тени не важно, кто ещё менял банки RAM_DL.
            GPU_MARK(t_dl);
            const bool written=dl&&(s.hq.info?s.palette_shadow.update_display_list({nullptr,write},s.bank,dl,bytes):
                                               write(nullptr,0x300000,dl,bytes/4));
            GPU_ADD(31,t_dl);
            if(!written){ms_error("OBJECT RAM_DL WRITE");return false;}
            // poll_swap retired the previous list before this inactive-bank
            // update. Texture DMA can proceed while SLOT1 receives DL changes.
            const uint32_t line=1;
            if(!write(nullptr,0x302054,&line,1)){ms_error("OBJECT RAM_DL SWAP");return false;}
            ++s.patched_lists;s.list_bytes+=bytes;s.list_patch_bytes+=s.hq.info?s.palette_shadow.bytes():bytes;
        }
        s.metrics.phases[4]+=ms_cycles()-began;FRAME_ADD(5,ms_cycles()-began);
    }
    if(!ms_resume_canvas()){ms_error("OBJECT PARKED SWAP");return false;}
    if(s.retired_frames!=s.frames){
        s.dma.retired();s.retired_frames=s.frames;
        if(!s.dma.expand(0)){ms_error("OBJECT LOADER RETIRE");return false;}
        s.visible_swaps.store(s.retired_frames,std::memory_order_release);
    }
    s.dma.submitted();s.presented=true;++s.frames;
    diag_part_sum+=s.video.diag_parts();diag_part_bytes+=s.video.diag_bytes();++diag_part_frames;
    if(MS_GFX_RECORD)record_frame(s.video);
    s.swap_submitted_at=ms_core->millis();
    command.release();
    // Keep the snapshot pinned for prediction. SLOT1 can execute the new
    // display list and the DMA worker can fill banks while the CPU looks ahead.
    began=ms_cycles();if(s.frames>=3)predict(scene);s.metrics.phases[3]+=ms_cycles()-began;FRAME_ADD(6,ms_cycles()-began);
    if(ms_snapshot_done)ms_snapshot_done();
    s.bank=s.hq.info?(s.bank+1)%hq_palette_banks:(s.bank+1)%3;
    if(!s.reported_columns&&s.video.zoom_columns()){
        s.reported_columns=true;
        ms_core->log("MS ZCOL firstFrame=%u matches=%u",s.frames,s.video.zoom_columns());
    }
    s.metrics.words=s.video.words();s.metrics.programs=s.video.spans();
    s.metrics.copied=s.video.pixels();s.metrics.universal=s.video.universal_sources();
    unsigned bytes=s.dma.transferred_bytes();s.metrics.dma=bytes-s.previous_dma;s.previous_dma=bytes;
    unsigned transfers=s.dma.transfers();s.metrics.misses+=transfers-s.previous_transfers;s.previous_transfers=transfers;
    s.metrics.lookup_hits=s.assets.lookup_hits();s.metrics.lookup_searches=s.assets.lookup_searches();
    return true;
}
bool ms_object_presented(){return state&&state->presented;}
void ms_object_dma_diag(unsigned out[7]){state->dma.diag(out);}
unsigned ms_object_held_frames(){return state?state->held_frames:0;}
void ms_object_lookahead_stats(unsigned& sends,unsigned& banks){sends=state?state->lookahead_sends:0;banks=state?state->lookahead_banks:0;}
void ms_object_strip_stats(unsigned& loads,unsigned& kb,unsigned& hints){
    loads=state?state->strip_loads.exchange(0,std::memory_order_relaxed):0;
    kb=state?state->strip_bytes.exchange(0,std::memory_order_relaxed)>>10:0;
    hints=state?state->strip_hints.exchange(0,std::memory_order_relaxed):0;
}
unsigned ms_object_render_fifo_wait_ms(){return state?state->renderer_fifo_wait_ms:0;}
void ms_object_part_diag(unsigned& parts,unsigned& kb){
    parts=diag_part_frames?diag_part_sum/diag_part_frames:0;kb=diag_part_frames?diag_part_bytes/diag_part_frames/1024:0;
    diag_part_sum=diag_part_bytes=diag_part_frames=0;
}
void ms_object_prefetch_stats(unsigned& loaded,unsigned& used,unsigned& reclaimed,unsigned& reclaimed_used){
    state->dma.prefetch_stats(loaded,used,&reclaimed,&reclaimed_used);
}
void ms_object_log_packed_banks(bool log){
    if(!state)return;
    auto say=[log](const char* format,auto... values){if(log)ms_core->log(format,values...);};   // counters reset either way
    say("MS RAM_DL lists=%u bytes=%u patched=%u",
                 state->patched_lists,state->list_bytes,state->list_patch_bytes);
    state->patched_lists=state->list_bytes=state->list_patch_bytes=0;
    if(state->hq.info){
        const auto layout=state->dma.blocked_layout();
        say("MS RAM_G impossibleFrames=%u fragmented=%u insufficient=%u",
                     layout.fragmented+layout.insufficient,layout.fragmented,layout.insufficient);
        if(state->parked_transitions)say("MS RAM_G parkedTransitions=%u",state->parked_transitions);
        if(layout.required)say("MS RAM_G denied need=%u available=%u largest=%u current=%u displayedOnly=%u",
                     layout.required,layout.available,layout.largest,layout.current,layout.displayed_only);
    }
    if(state->hq.info){
        say("MS HQ materialPageReads=%u batchRecords=%u batchPages=%u requestBytes=%u format=PALETTED8/ARGB8888",
            state->book_reads.exchange(0,std::memory_order_relaxed),state->batched_records,state->batched_pages,state->book_wire_bytes);
        state->batched_records=state->batched_pages=state->book_wire_bytes=0;
    }
    if(usb_loader.bench[0])say("%s",usb_loader.bench);
    const auto fences=state->commands.take_fence_stats();
    say("MS SLOT1 fences=%u commandWaitMs=%u maxCommandWaitMs=%u",
                 fences.calls,fences.wait_ms,fences.max_ms);
    const unsigned bytes=state->raw_cut_bytes.load(std::memory_order_relaxed);
    if(bytes)say("MS CUT DMA totalBytes=%u totalMs=%u",bytes,state->raw_cut_ms.load(std::memory_order_relaxed));
    if(!ms_packed_bank_count)return;
    const unsigned shared=state->dma.shared_warms();
    say("MS ZLIB GPU fills=%u wireBytes=%u transferMs=%u sharedWarms=%u workerFifoWaitMs=%u renderFifoWaitMs=%u retries=%u",
        state->packed_banks.exchange(0,std::memory_order_relaxed),
        state->packed_bytes.exchange(0,std::memory_order_relaxed),
        state->packed_ms.exchange(0,std::memory_order_relaxed),shared-state->last_shared_warms,
        state->worker_fifo_wait_ms.exchange(0,std::memory_order_relaxed),state->renderer_fifo_wait_ms,
        state->packed_retries.exchange(0,std::memory_order_relaxed));
    state->last_shared_warms=shared;
    state->renderer_fifo_wait_ms=0;
}
bool ms_object_pending(){return state&&state->pending;}
void ms_object_level_window(unsigned& queued,unsigned& capacity){
    queued=level_queued.exchange(0,std::memory_order_relaxed);capacity=level_capacity.exchange(0,std::memory_order_relaxed);
}
bool ms_object_level_plan(){return level_plan_on;}
void ms_object_composition(unsigned out[13]){if(state)state->dma.composition(out);else for(unsigned i=0;i<13;++i)out[i]=0;}
void ms_object_evictions(unsigned out[8]){if(state)state->dma.evictions(out);else for(unsigned i=0;i<8;++i)out[i]=0;}
void ms_object_usb_window(unsigned out[7]){
    auto& u=usb_loader;
    std::atomic<unsigned>* fields[7]={&u.banks,&u.raw,&u.wire,&u.ramg,&u.read_ms,&u.inflate_kcyc,&u.write_ms};
    for(unsigned i=0;i<7;++i)out[i]=fields[i]->exchange(0,std::memory_order_relaxed);
}
void ms_object_usb_stop(){
    auto& u=usb_loader;
    u.running.store(false,std::memory_order_release);
    if(u.reader_signal)ms_core->signal_give(u.reader_signal);
    while(u.live.load(std::memory_order_acquire))ms_core->delay(1);
    for(auto& s:u.slot){if(s.input)ms_core->free(s.input);s.input=nullptr;}
    u.input_bytes=0;
}
MsObjectMetrics ms_object_metrics(){return state?state->metrics:MsObjectMetrics{};}
void ms_object_phases(uint32_t* out){for(unsigned i=0;i<10;++i){out[i]=state?state->metrics.phases[i]:0;if(state)state->metrics.phases[i]=0;}}
void ms_object_close(){if(state){state->started.store(false,std::memory_order_release);state->~State();ms_core->free(state);state=nullptr;}}
