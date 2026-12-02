// SPDX-License-Identifier: MIT
// Offline IMA ADPCM/FLAC/Ogg Opus music and IMA ADPCM/PCM effects. File reads run in the asset worker;
// this consumer owns native decoding/mixing on CPU0, independently of rendering.
#include "port.h"
#include "audio_bank.h"
#include "audio_events.h"
// Замер громкости — четыре двухполюсных фильтра на каждый кадр: собраны с -O2, чтобы zm_level_biquad
// встроился (при -Os это четыре вызова на кадр), остальной файл — с -Os.
#pragma GCC push_options
#pragma GCC optimize("O2")
#include "zm_level.h"
#pragma GCC pop_options
#include <new>
#include <cstdio>
#include <cstring>
uint32_t ms_audio_prof[4];
std::atomic<uint32_t> ms_mixed_sfx_cycles{0};
namespace {
mslug::AudioBank* bank;
void* opus_scratch;
constexpr unsigned sound_page_bytes=16384;
uint8_t* sound_pages[2*1024*1024/sound_page_bytes]{};
mslug::ResidentEffects* sound_decoders=nullptr;
uint32_t sound_memory_reads=0;
bool read_sound_ram(void*,uint32_t at,uint8_t* out,unsigned bytes){
    if(at>ms_resident_sfx_bytes||bytes>ms_resident_sfx_bytes-at)return false;
    ++sound_memory_reads;
    while(bytes){
        const unsigned offset=at%sound_page_bytes;
        unsigned n=sound_page_bytes-offset;if(n>bytes)n=bytes;
        std::memcpy(out,sound_pages[at/sound_page_bytes]+offset,n);
        at+=n;out+=n;bytes-=n;
    }
    return true;
}
uint8_t* effect_memory[mslug::AudioBank::cache_arenas];
uint8_t* owned_attacks[MsAttackPlan::page_limit]{};
// PCM pages shared by voices; replay from PSRAM. 3 x 96 KiB (was 128): the rest holds the fourth snapshot
// slot of the two-frame display delay (game.cpp add_delay_slot).
constexpr unsigned effect_arena_bytes=96*1024,effect_arenas=3;
bool effects_prepared=false;
std::atomic<bool> running{false},done{true};
void* audio_start;
constexpr unsigned audio_stack_bytes=6144;
std::atomic<uint32_t> queued_until{0};
bool measure_queue=false;
std::atomic<uint32_t> head{0},tail{0},driver_clock{0},attenuation{0},last_music{0},last_start{0};
std::atomic<uint32_t> music_serial{0};
struct Event {uint32_t kind,descriptor,clock;};
Event events[256]{};
mslug::AssetFrame input_frame{};
mslug::AssetFrame music_window{};
uint32_t music_first=0,music_end=0;
// IMA needs fewer bytes for the same time ahead. Avoid filling half a second
// of the shared SD budget on a track change when the decoder needs one block.
unsigned music_blocks=32,music_stride=4;
bool music_aligned=false;
unsigned read_calls;
unsigned wait_ms,max_wait_ms;
unsigned music_window_updates,music_demand_hits,music_demand_waits;
std::atomic<unsigned> cached_effect_hints{0};
constexpr unsigned mix_block=mslug::AudioBank::block;
constexpr unsigned reserve_frames=8*mix_block;
// Смешение пачками: задача ждёт, пока в резерве освободится место на burst_blocks блоков (~12 мс), и
// готовит их подряд, а между пачками спит по idle_sleep_ms. Раньше она просыпалась каждую 1 мс и готовила
// по одному блоку за пробуждение: код звука каждый раз заново подгружался в общий с логикой кэш команд.
// Очередь прошивки по-прежнему доливается до queued_limit_ms каждое пробуждение; в резерве остаётся не
// меньше 8-2 блоков без расхода за сон (pcm_spare >= 3 блоков для ms_audio_prefetch_ready): запас на ожидание
// чтения звука (на плате до ~40 мс, в эмуляторе на боссе до ~70 мс) почти прежний. Если очередь
// прошивки мелеет ниже low_queue_ms, блок готовится сразу.
constexpr unsigned burst_blocks=2,idle_sleep_ms=4,low_queue_ms=40;
static_assert((reserve_frames&(reserve_frames-1))==0);
alignas(4) float pcm_reserve[reserve_frames*2];
// Only the audio task touches these cursors, including inside its read callback.
// The producer publishes a complete, level-processed block before it can drain.
uint32_t produced=0,delivered=0;
unsigned prime_frames=0,io_feed_frames=0;
std::atomic<unsigned> pcm_spare{0};
bool primed=false;
zm_level_t level{};
unsigned queued_limit_ms=100;
unsigned prime_limit_frames=2048;
unsigned ready_cap_ms=80;
bool feed_pcm(bool waiting_for_input){
    while(delivered!=produced&&running.load(std::memory_order_relaxed)&&ms_running.load()){
        if(measure_queue&&ms_core->pcm_queued_ms()>queued_limit_ms)break;
        const unsigned at=delivered&(reserve_frames-1);
        unsigned count=produced-delivered;
        if(count>reserve_frames-at)count=reserve_frames-at;
        if(count>mix_block)count=mix_block;
        const int n=ms_core->pcm_write(pcm_reserve+2*at,count);
        if(n<0||unsigned(n)>count){ms_error("PCM OUTPUT");return false;}
        delivered+=unsigned(n);
        if(waiting_for_input)io_feed_frames+=unsigned(n);
        if(!primed&&(prime_frames+=unsigned(n))>=prime_limit_frames){
            ms_core->pcm_pause(0);primed=true;
            ms_core->log("MS AUDIO primed=%u frames, core=0",prime_frames);
        }
        if(unsigned(n)<count)break;
    }
    return true;
}
void release_input(){if(input_frame.serial){ms_assets.release_frame(input_frame);input_frame={};}read_calls=0;}
void release_music_window(){
    if(music_window.serial)ms_assets.release_frame(music_window);
    music_window={};
}
void prefetch_music_input(){
    uint32_t file;unsigned bytes;
    if(!bank->music_input_range(file,bytes)){release_music_window();return;}
    constexpr unsigned block_bytes=mslug::AsyncAssets::block_bytes;
    uint32_t first=file/block_bytes;const uint32_t end=(file+bytes-1)/block_bytes+1;
    // IMA: окно начинается на границе music_stride блоков DAT (8 по 2 КиБ = страница кэша Evo 16 КиБ) и
    // сдвигается на неё: новые 16 КиБ — одно чтение E4 ровно одной страницы, без перехода через её границу.
    if(music_aligned)first&=~(music_stride-1);
    if(music_window.serial&&music_end==end&&first>=music_first&&first-music_first<music_stride)return;
    const auto next=ms_assets.begin_frame();
    if(!next.serial)return;
    const uint32_t last=first+music_blocks<end?first+music_blocks:end;
    for(uint32_t block=first;block<last;++block){
        const auto status=ms_assets.request(next,block,mslug::AsyncAssets::stream_priority);
        if(status!=mslug::AssetStatus::pending&&status!=mslug::AssetStatus::ready){
            ms_assets.release_frame(next);
            return;
        }
    }
    release_music_window();
    music_window=next;
    music_first=first;
    music_end=end;
    ++music_window_updates;
}
void hint_audio_range(uint32_t file,unsigned bytes,bool effect){
    constexpr unsigned block_bytes=mslug::AsyncAssets::block_bytes;
    const uint32_t last_byte=file+bytes-1;
    const unsigned last=last_byte/block_bytes;
    unsigned skipped=0;
    for(unsigned block=file/block_bytes;block<=last;++block){
        const uint32_t at=block*block_bytes;
        const uint32_t begin=at<file?file:at;
        const uint32_t end=at+(block_bytes-1)<last_byte?at+(block_bytes-1):last_byte;
        if(effect&&bank->effect_range_cached(begin,end-begin+1))++skipped;
        else ms_assets.hint(block,mslug::AsyncAssets::stream_priority);
    }
    if(skipped)cached_effect_hints.fetch_add(skipped,std::memory_order_relaxed);
}
void hint_effect(uint32_t file,unsigned bytes){hint_audio_range(file,bytes,true);}
// Звук нашёл в этих байтах искажённый блок: снять свои закрепления и забыть блоки кэша чтения,
// следующее чтение пойдёт с карты заново (линия Z80→ESP не проверяет медиаблоки).
unsigned forget_refused=0;
void forget_audio_range(uint32_t file,unsigned bytes){
    release_input();release_music_window();
    constexpr unsigned block_bytes=mslug::AsyncAssets::block_bytes;
    for(uint32_t block=file/block_bytes;block<=(file+bytes-1)/block_bytes;++block)
        if(!ms_assets.drop(block))++forget_refused;
}
void hint_audio(uint32_t descriptor,bool effect){uint32_t file;unsigned bytes;
    if(bank&&bank->prefetch_range(descriptor,file,bytes))hint_audio_range(file,bytes,effect);
}
bool read(void*,uint32_t at,uint8_t* out,unsigned bytes){
    if(++read_calls>=16)release_input();
    if(running.load(std::memory_order_relaxed))prefetch_music_input();
    if(!input_frame.serial)input_frame=ms_assets.begin_frame();
    if(!input_frame.serial)return false;
    uint32_t limit=ms_sections[MS_AUDIO].offset+ms_sections[MS_AUDIO].bytes;
    while(bytes&&ms_running.load()){
        uint32_t block=at/2048;unsigned offset=at&2047,n=2048-offset;if(n>bytes)n=bytes;
        // Кэш блоков (общий с графикой) может быть весь закреплён: это не
        // ошибка — свои закрепления отпускаем и ждём место (до 2 с).
        auto state=ms_assets.request(input_frame,block,mslug::AsyncAssets::demand_priority);
        for(unsigned tries=0;state==mslug::AssetStatus::busy&&tries<2000&&ms_running.load();++tries){
            release_input();if(!feed_pcm(true))return false;ms_core->delay(1);
            input_frame=ms_assets.begin_frame();if(!input_frame.serial)return false;
            state=ms_assets.request(input_frame,block,mslug::AsyncAssets::demand_priority);
        }
        if(state!=mslug::AssetStatus::pending&&state!=mslug::AssetStatus::ready)return false;
        const bool streamed=music_window.serial&&block>=music_first&&block-music_first<music_blocks&&block<music_end;
        if(streamed){
            if(state==mslug::AssetStatus::ready)++music_demand_hits;
            else ++music_demand_waits;
        }else for(unsigned ahead=1;ahead<=3;++ahead){
            const uint64_t file=uint64_t(block+ahead)*2048;
            if(file>=limit)break;
            if(bank&&bank->effect_range_cached(uint32_t(file),2048))continue;
            ms_assets.request(input_frame,block+ahead,mslug::AsyncAssets::stream_priority);
        }
        const uint8_t* source=nullptr;
        uint32_t began=ms_core->millis();
        while(ms_running.load()&&!(source=ms_assets.view(input_frame,block))){
            auto status=ms_assets.status(input_frame);if(status!=mslug::AssetStatus::pending&&status!=mslug::AssetStatus::ready)return false;
            if(!feed_pcm(true))return false;
            ms_core->delay(1);
        }
        if(!source)return false;
        unsigned waited=ms_core->millis()-began;wait_ms+=waited;if(waited>max_wait_ms)max_wait_ms=waited;
        __builtin_memcpy(out,source+offset,n);
        at+=n;out+=n;bytes-=n;
    }
    return !bytes;
}
bool command(const Event& event){
    switch(event.kind){
    case MS_AUDIO_MUSIC:level.ready=0;return bank->play(event.descriptor);
    case MS_AUDIO_EFFECT:return bank->play(event.descriptor);
    case MS_AUDIO_STOP_MUSIC:bank->stop_music();break;
    case MS_AUDIO_STOP_EFFECTS:bank->stop_effects();break;
    case MS_AUDIO_STOP_GROUP:bank->stop_group(event.descriptor);break;
    }
    return true;
}
}
namespace {
void mix(){
    uint32_t next=ms_core->millis(),fraction=0;bool ok=true;
    produced=delivered=prime_frames=io_feed_frames=0;primed=false;
    uint32_t window=next;unsigned blocks=0,late=0;
    uint32_t mix_cycles=0,input_start=bank->input_cycles();
    uint32_t initial=0,initial_start=0;
    for(;;){uint32_t serial=music_serial.load(std::memory_order_acquire);if(serial&1){ms_core->delay(1);continue;}
        initial=last_music.load();initial_start=last_start.load();if(serial==music_serial.load(std::memory_order_acquire))break;}
    if(initial){int32_t delta=int32_t(driver_clock.load()-initial_start);uint32_t elapsed=delta>0?uint32_t(delta):0;
        ok=bank->play(initial,uint32_t(uint64_t(elapsed)*44100/55555));}
    bool bursting=false;
    unsigned bad_logged=0;
    while(ok&&running.load()&&ms_running.load()){
        uint32_t end=head.load(std::memory_order_acquire),at=tail.load(std::memory_order_relaxed);
        while(at!=end&&ok){ok=command(events[at&255]);tail.store(++at,std::memory_order_release);}
        if(ok)prefetch_music_input();
        if(!feed_pcm(false)){ok=false;break;}
        pcm_spare.store(produced-delivered,std::memory_order_release);
        unsigned queued=0;
        if(measure_queue){
            queued=ms_core->pcm_queued_ms();
            queued_until.store(ms_core->millis()+queued,std::memory_order_release);
            if(primed && queued>=16)ms_core0_rest_audio();
        }else if(primed && produced-delivered>=3*mix_block){
            ms_core0_rest_audio();
        }
        const unsigned free_frames=reserve_frames-(produced-delivered);
        if(free_frames<mix_block){bursting=false;ms_core->delay(measure_queue&&primed?idle_sleep_ms:1);continue;}
        if(measure_queue&&primed&&!bursting&&free_frames<burst_blocks*mix_block&&queued>=low_queue_ms){
            ms_core->delay(idle_sleep_ms);continue;
        }
        bursting=true;
        float* mixed=pcm_reserve+2*(produced&(reserve_frames-1));
        float gain=(255-attenuation.load(std::memory_order_relaxed))*(1.0f/255);
        // громкость музыки и эффектов с экрана OPTION (0..10)
        float music_gain=gain*ms_sound_level[0].load(std::memory_order_relaxed)*0.1f,effect_gain=ms_sound_level[1].load(std::memory_order_relaxed)*0.1f;
        const uint32_t effects_before=bank->effect_cycles();
        const uint32_t began=ms_cycles(),input=bank->input_cycles();
        if(ok)ok=bank->render(mixed,mslug::AudioBank::block,music_gain,effect_gain);
        if(bank->bad_blocks()!=bad_logged){
            bad_logged=bank->bad_blocks();
            ms_core->log("MS AUDIO BAD BLOCK file=%08X bad=%u silenced=%u pinnedKeep=%u",
                         unsigned(bank->last_bad_file()),bad_logged,bank->silenced_blocks(),forget_refused);
        }
        const uint32_t mixed_cycles=ms_cycles()-began,io_cycles=bank->input_cycles()-input;
        ms_mixed_sfx_cycles.fetch_add(bank->effect_cycles()-effects_before,std::memory_order_relaxed);
        mix_cycles+=mixed_cycles>io_cycles?mixed_cycles-io_cycles:0;
        ms_audio_prof[1]+=mixed_cycles;++ms_audio_prof[2];
        release_input();
        if(!ok)break;
        if(!level.ready)zm_level_init(&level,44100,ZM_LEVEL_BASE_DB,ZM_LEVEL_MIN_DB);
        zm_level_process(&level,mixed,mslug::AudioBank::block);
        produced+=mix_block;
        if(!feed_pcm(false)){ok=false;break;}
        fraction+=mslug::AudioBank::block*1000;next+=fraction/44100;fraction%=44100;
        uint32_t now=ms_core->millis();if(int32_t(now-next)>16)++late;if(int32_t(now-next)>100)next=now;
        // The full software queue yields at the top of the loop. While DMA is
        // running low, use this time slice to refill it before other work.
        // Once primed, a burst runs to a full reserve without yielding: the top of the loop sleeps then.
        if(!measure_queue||(!primed&&produced-delivered>=reserve_frames-mix_block&&
                            ms_core->pcm_queued_ms()>=ready_cap_ms))ms_core->delay(1);
        if(++blocks&&ms_core->millis()-window>=5000){
            unsigned queued=0;
            if(ms_core->size>=offsetof(zm_core_t,pcm_queued_ms)+sizeof(ms_core->pcm_queued_ms)&&ms_core->pcm_queued_ms)queued=ms_core->pcm_queued_ms();
            // Журнал платы короткий: эти строки — только в окна полного отчёта (ms_log_verbose).
            const bool verbose=ms_log_verbose.load(std::memory_order_relaxed);
            const unsigned hint_skips=cached_effect_hints.exchange(0,std::memory_order_relaxed);
            const auto decode=bank->take_decode_profile();
            const auto effects=bank->take_effect_profile();
            const uint32_t input_now=bank->input_cycles();
            if(verbose||late){
            ms_core->log("MS AUDIO native=1 core=0 blocks=%u ms=%u late=%u queuedMs=%u SDwait=%u maxwait=%u",blocks,ms_core->millis()-window,late,queued,wait_ms,max_wait_ms);
            }
            if(verbose){
            ms_core->log("MS AUDIO PCM cacheHits=%u cacheReads=%u fastPageHits=%u cachedHintSkips=%u attackHits=%u",
                         bank->cache_hits(),bank->cache_reads(),bank->cache_fast_hits(),hint_skips,bank->attack_hits());
            ms_core->log("MS AUDIO INPUT windows=%u ready=%u pending=%u",music_window_updates,music_demand_hits,music_demand_waits);
            ms_core->log("MS AUDIO reserveFrames=%u fedDuringInputWait=%u",produced-delivered,io_feed_frames);
            if(bank->has_resident_effects())ms_core->log("MS SFX RAM reads=%u fileReads=%u cachedPcmFrames=%u",sound_memory_reads,ms_file.sound_file_reads(),bank->warm_frames());
            ms_core->log("MS AUDIO CPU mixCycles=%u readCycles=%u decodeCycles=%u decodedFrames=%u decodeBlocks=%u",
                         mix_cycles,input_now-input_start,decode.cycles,decode.frames,decode.blocks);
            ms_core->log("MS SFX %s decodeCycles=%u decodedFrames=%u decodeBlocks=%u",bank->has_resident_effects()?"Opus":"IMA",effects.cycles,effects.frames,effects.blocks);
            }
            input_start=input_now;mix_cycles=0;
            window=ms_core->millis();blocks=late=wait_ms=max_wait_ms=0;
        }
    }
    release_input();release_music_window();if(!ok&&ms_running.load())ms_error(bank->error());
}
void task(void*){
    while(ms_running.load(std::memory_order_acquire)){
        const int status=ms_core->signal_wait(audio_start,1000);
        if(status==ZM_TIMEOUT)continue;
        if(status!=ZM_OK)ms_error("AUDIO START WAIT");
        else if(running.load(std::memory_order_acquire)&&ms_running.load())mix();
        break;
    }
    done.store(true,std::memory_order_release);
}
}
extern "C" void ms_audio_event(unsigned kind,uint32_t descriptor,uint32_t clock){
    if(kind==MS_AUDIO_MUSIC||kind==MS_AUDIO_STOP_MUSIC){
        music_serial.fetch_add(1,std::memory_order_acq_rel);last_start=clock;last_music=kind==MS_AUDIO_MUSIC?descriptor:0;
        music_serial.fetch_add(1,std::memory_order_release);
    }
    if(!running.load(std::memory_order_acquire))return;
    if(kind==MS_AUDIO_MUSIC||kind==MS_AUDIO_EFFECT)hint_audio(descriptor,kind==MS_AUDIO_EFFECT);
    uint32_t next=head.load(std::memory_order_relaxed);
    while(next-tail.load(std::memory_order_acquire)==256&&running.load()&&ms_running.load())ms_core->delay(1);
    if(!running.load()||!ms_running.load())return;
    events[next&255]={kind,descriptor,clock};head.store(next+1,std::memory_order_release);
}
extern "C" void ms_audio_driver_state(uint32_t clock,unsigned gain){driver_clock.store(clock,std::memory_order_relaxed);attenuation.store(gain,std::memory_order_relaxed);}
bool ms_audio_parallel(){return running.load(std::memory_order_acquire);}
bool ms_audio_graphics_ready(unsigned minimum_ms){
    if(minimum_ms>ready_cap_ms)minimum_ms=ready_cap_ms;
    return !running.load(std::memory_order_acquire)||!measure_queue||
        int32_t(queued_until.load(std::memory_order_acquire)-ms_core->millis())>=int32_t(minimum_ms);
}
bool ms_audio_prefetch_ready(){
    constexpr unsigned headroom_ms=80;
    return !running.load(std::memory_order_acquire)||
        (measure_queue&&ready_cap_ms>=headroom_ms&&
         pcm_spare.load(std::memory_order_acquire)>=3*mix_block&&ms_audio_graphics_ready(headroom_ms));
}
void ms_audio_reserve(){
    running.store(false,std::memory_order_relaxed);
    audio_start=ms_core->signal_create();
    if(!audio_start){ms_error("AUDIO START SIGNAL");return;}
    done.store(false,std::memory_order_relaxed);
    // Стек микшера — сразу в PSRAM: внутреннего ОЗУ после куска code_ram (MSCODE4) на плате 0.1.158 остаётся
    // ~12 КБ кусками до 5 КБ, и его ждут прошивка (Wi-Fi, DMA) и стек отрисовки. Flash ESP микшер не пишет.
    const int status=ms_core->task_start(task,nullptr,audio_stack_bytes|ZM_TASK_STACK_PSRAM_FIRST,5,0);
    if(status!=ZM_OK){
        done.store(true,std::memory_order_release);
        char message[48];
        std::snprintf(message,sizeof message,"AUDIO TASK %d STACK %u",status,audio_stack_bytes);
        ms_error(message);
        return;
    }
    ms_core->log("MS AUDIO stack=%u bytes in PSRAM",audio_stack_bytes);
}
bool ms_audio_open(){
    effects_prepared=false;cached_effect_hints.store(0,std::memory_order_relaxed);
    pcm_spare.store(0,std::memory_order_relaxed);
    queued_until=0;measure_queue=ms_core->size>=offsetof(zm_core_t,pcm_queued_ms)+sizeof(ms_core->pcm_queued_ms)&&ms_core->pcm_queued_ms;
    head=tail=0;last_music=last_start=driver_clock=attenuation=music_serial=0;input_frame={};read_calls=wait_ms=max_wait_ms=0;level.ready=0;
    music_window={};music_first=music_end=music_window_updates=music_demand_hits=music_demand_waits=0;
    void* memory=ms_alloc(sizeof(mslug::AudioBank));
    if(!memory){ms_error("AUDIO PLAYER MEMORY");return false;}
    bank=new(memory) mslug::AudioBank();
    bool ok=bank->start({nullptr,read},ms_sections[MS_AUDIO].offset,ms_sections[MS_AUDIO].bytes,nullptr);release_input();
    if(!ok){ms_error(bank->error());return false;}
    const bool ima=bank->has_ima_music();
    const bool opus=bank->has_opus_music();
    if(bank->resident_bytes()!=ms_resident_sfx_bytes){ms_error("RESIDENT SFX DIRECTORY");return false;}
    if(opus||bank->has_resident_effects()){
        opus_scratch=ms_alloc(mslug::OggOpus::scratch_bytes);
        if(!opus_scratch){ms_error("OPUS WORKSPACE MEMORY");return false;}
        bank->opus_workspace(opus_scratch);
    }
    bank->timing(ms_cycles);
    bank->effect_prefetch(hint_effect);
    bank->forget_reads(forget_audio_range);
    // IMA: окно 16 блоков (32 КиБ, ~740 мс музыки), сдвиг на 8 — на плате чтение E4 стоит ~24 мс плюс ~1,3 мс
    // на КиБ, и при сдвиге на 2 блока (4 КиБ) одна музыка занимала около трети канала Z80.
    music_blocks=opus?4:ima?16:32;
    music_stride=opus?1:ima?8:4;
    music_aligned=ima&&!opus;
    unsigned dma_frames=3840;
    if(ms_core->size>=offsetof(zm_core_t,pcm_low_latency)+sizeof(ms_core->pcm_low_latency)&&ms_core->pcm_low_latency)dma_frames=ms_core->pcm_low_latency(0);
    queued_limit_ms=(dma_frames*1000+44099)/44100+12;
    // Leave room for one mixer block on firmware with a smaller PCM queue.
    ready_cap_ms=dma_frames>mslug::AudioBank::block?(dma_frames-mslug::AudioBank::block)*1000/44100:0;
    // Keep one mixer block free at the maximum DMA fill.
    prime_limit_frames=dma_frames>=3840?3584:1024;
    ms_core->log("MS AUDIO music=%s effects=%s rate=44100 audioCore=0 renderCore=1 inputKiB=%u primeFrames=%u",
                 opus?"Ogg Opus":ima?"IMA ADPCM":"FLAC",bank->has_resident_effects()?"resident Ogg Opus":bank->has_ima_effects()?"IMA ADPCM":"PCM16",
                 music_blocks*2,prime_limit_frames);
    zm_pcm_format_t format{44100,2};if(ms_core->pcm_open(&format)!=ZM_OK){ms_error("PCM OPEN");return false;}
    ms_core->pcm_pause(1);return true;
}
void ms_audio_prepare_effects(){
    if(effects_prepared)return;
    effects_prepared=true;
    if(bank->has_resident_effects()){
        if(!ms_loading(MS_LOAD_SECTIONS_END,"LOADING SOUND EFFECTS")){ms_error("SOUND LOADER DISPLAY");return;}
        void* memory=ms_alloc(sizeof(mslug::ResidentEffects));
        if(!memory){ms_error("RESIDENT SFX VOICES");return;}
        sound_decoders=new(memory) mslug::ResidentEffects();
        if(!sound_decoders->prepare({nullptr,read_sound_ram},opus_scratch)){ms_error("RESIDENT SFX DECODERS");return;}
        uint32_t crc=~0u;
        for(unsigned at=0;at<ms_resident_sfx_bytes;at+=sound_page_bytes){
            unsigned bytes=ms_resident_sfx_bytes-at;if(bytes>sound_page_bytes)bytes=sound_page_bytes;
            auto*& page=sound_pages[at/sound_page_bytes];
            page=static_cast<uint8_t*>(ms_alloc(bytes));
            if(!page){ms_core->log("MS SFX allocation stopped at %u of %u",at,ms_resident_sfx_bytes);ms_error("RESIDENT SFX MEMORY");return;}
            if(!ms_read(bank->resident_start()+at,page,bytes)){ms_error("RESIDENT SFX LOAD");return;}
            for(unsigned i=0;i<bytes;++i){crc^=page[i];for(unsigned b=0;b<8;++b)crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));}
        }
        if(~crc!=ms_resident_sfx_crc){ms_error("RESIDENT SFX CRC");return;}
        sound_memory_reads=0;
        bank->resident_effects(sound_decoders);
        // Most repeated commands in the native attract and sustained-fire traces.
        constexpr uint32_t repeated_effects[]={0x92b0,0x8e3c,0x8dd0,0x92e6};
        for(uint32_t effect:repeated_effects){
            const unsigned bytes=bank->warm_effect(effect);
            ms_core->log("MS SFX decoded resident effect=%04X bytes=%u",effect,bytes);
        }
        ms_file.watch_resident_sound(bank->resident_start(),ms_resident_sfx_bytes);
        ms_core->log("MS SFX resident Ogg bytes=%u crc=%08X sharedFilter=%u",ms_resident_sfx_bytes,~crc,unsigned(sound_decoders->shared_filter_active()));
        return;
    }
    constexpr unsigned page_bytes=16384;
    unsigned sizes[effect_arenas]{},dynamic_bytes=0;
    for(unsigned k=0;k<effect_arenas;++k){
        // A fragmented heap can still hold complete effect pages.
        for(unsigned bytes=effect_arena_bytes;bytes>=page_bytes;bytes/=2){
            effect_memory[k]=static_cast<uint8_t*>(ms_alloc(bytes));
            if(effect_memory[k]){sizes[k]=bytes;dynamic_bytes+=bytes;break;}
        }
    }
    const uint8_t* pages[MsAttackPlan::page_limit]{};
    unsigned loaded=0,borrowed=0;
    if(ms_attacks.count&&!ms_loading(MS_LOAD_SECTIONS_END,"LOADING SOUND EFFECTS")){
        ms_error("SOUND LOADER DISPLAY");return;
    }
    while(loaded<(ms_attacks.count+15)/16){
        auto* memory=static_cast<uint8_t*>(ms_alloc(page_bytes));
        unsigned donor=effect_arenas;
        // Small independent PSRAM allocations also fit a fragmented heap.
        // Keep at least 128 KiB for streaming if the remaining heap fills.
        if(!memory){
            if(dynamic_bytes<128*1024+page_bytes)break;
            for(unsigned k=0;k<effect_arenas;++k)if(sizes[k]>=page_bytes){donor=k;break;}
            if(donor==effect_arenas)break;
            memory=effect_memory[donor]+sizes[donor]-page_bytes;
        }
        if(!ms_load_attack_page(loaded,memory)){
            if(donor==effect_arenas)ms_core->free(memory);
            break;
        }
        if(donor==effect_arenas)owned_attacks[loaded]=memory;
        else{sizes[donor]-=page_bytes;dynamic_bytes-=page_bytes;borrowed+=page_bytes;}
        pages[loaded++]=memory;
    }
    for(unsigned k=0;k<effect_arenas;++k)bank->effect_cache(k,effect_memory[k],sizes[k]);
    // This mono effect plays against several positions of the long stereo 91D6
    // sample during the attract sequence. Keeping its complete body avoids
    // jumping between the two streams on the shared storage channel.
    const int pinned=bank->pin_effect_body(0x91bf);
    if(pinned<0){ms_error(bank->error());return;}
    ms_core->log("MS SFX pinnedBody=91BF bytes=%u",unsigned(pinned));
    const unsigned blocks=loaded*16<ms_attacks.count?loaded*16:ms_attacks.count;
    bank->effect_attacks(ms_attacks.blocks,pages,blocks);
    ms_core->log("MS SFX residentAttackBlocks=%u bytes=%u borrowedBytes=%u",blocks,blocks*1024,borrowed);
    ms_core->log("MS AUDIO effectCacheBytes=%u",dynamic_bytes);
}
bool ms_audio_enable(){
    ms_audio_prepare_effects();
    if(!ms_running.load(std::memory_order_acquire))return false;
    hint_audio(last_music.load(std::memory_order_acquire),false);
    running.store(true,std::memory_order_release);
    ms_core->signal_give(audio_start);
    return true; // The audio task resumes playback after filling the startup buffer.
}
void ms_audio_join(){
    running.store(false,std::memory_order_release);
    if(done.load(std::memory_order_acquire))return;
    ms_core->signal_give(audio_start);
    while(!done.load(std::memory_order_acquire))ms_core->delay(1);
}
void ms_audio_close(){
    ms_audio_join();
    release_input();
    for(auto& m:effect_memory)if(m){ms_core->free(m);m=nullptr;}
    for(auto& m:owned_attacks)if(m){ms_core->free(m);m=nullptr;}
    if(sound_decoders){
        sound_decoders->~ResidentEffects();
        ms_core->free(sound_decoders);sound_decoders=nullptr;
    }
    for(auto& page:sound_pages)if(page){ms_core->free(page);page=nullptr;}
    if(bank){bank->~AudioBank();ms_core->free(bank);bank=nullptr;}
    if(opus_scratch){ms_core->free(opus_scratch);opus_scratch=nullptr;}
}
