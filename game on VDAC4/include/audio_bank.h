// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"
#include "foxen-flac.h"
#include "ogg_opus.h"
#include "resident_effects.h"
#include <atomic>
namespace mslug {
// The ROM driver selects immutable, PC-rendered resources. One audio consumer
// owns this player. No YM/FM/ADPCM synthesis is linked into it.
class AudioBank {
public:
    ~AudioBank();
    static constexpr unsigned rate=44100,block=256;
    bool start(AssetReader reader,uint32_t offset,uint32_t bytes,void* decoder_memory);
    bool play(uint32_t descriptor,uint32_t skip_frames=0);
    bool prefetch_range(uint32_t descriptor,uint32_t& file,unsigned& bytes)const;
    // Remaining compressed input of the current part. The audio task owns
    // the decoder and uses this range to queue reads without advancing it.
    bool music_input_range(uint32_t& file,unsigned& bytes)const;
    // Queue compressed SFX pages through the caller's asynchronous reader.
    void effect_prefetch(void (*hint)(uint32_t file,unsigned bytes)){effect_hint_=hint;}
    // Линия Z80→ESP везёт медиаблоки без контрольной суммы: искажённый байт доходит до звука. Блок IMA с
    // неверным заголовком читается с карты заново (forget снимает эти байты из кэша чтения); не вышло и
    // во второй раз — вместо блока тишина, игра идёт дальше.
    void forget_reads(void (*forget)(uint32_t file,unsigned bytes)){forget_=forget;}
    unsigned bad_blocks()const{return bad_blocks_;}
    unsigned silenced_blocks()const{return silenced_blocks_;}
    uint32_t last_bad_file()const{return last_bad_file_;}
    void stop_music(){music_.active=false;}
    void stop_effects();
    void stop_group(uint32_t group);
    bool render(float* output,unsigned frames,float music_gain=1.0f,float effect_gain=1.0f);
    const char* error()const{return error_;}
    bool has_ima_music()const{return ima_music_;}
    bool has_ima_effects()const{return ima_effects_;}
    bool has_opus_music()const{return opus_music_;}
    bool has_resident_effects()const{return resident_end_>resident_begin_;}
    uint32_t resident_start()const{return base_+resident_begin_;}
    unsigned resident_bytes()const{return resident_end_-resident_begin_;}
    void resident_effects(ResidentEffects* effects){effect_decoders_=effects;}
    unsigned warm_effect(uint32_t descriptor);
    uint32_t warm_frames() const{return warm_frames_;}
    void opus_workspace(void* scratch){opus_.workspace(scratch);}
    void timing(uint32_t (*clock)()){cycles_=clock;}
    uint32_t input_cycles()const{return input_cycles_;}
    struct DecodeProfile {uint32_t cycles,frames,blocks;};
    DecodeProfile take_decode_profile(){const auto p=decode_prof_;decode_prof_={};return p;}
    DecodeProfile take_effect_profile(){const auto p=effect_prof_;effect_prof_={};return p;}
    uint32_t effect_cycles()const{return effect_prof_.cycles;}
    static unsigned decoder_bytes(){return fx_flac_size(1024,2);}
    // Encoded effects share page arenas. Each playing IMA voice keeps only
    // its current decoded block, which may span several mix calls.
    static constexpr unsigned cache_entries=128;
    // Несколько отдельных арен: при раздробленной PSRAM не нужен один большой блок.
    static constexpr unsigned cache_arenas=4;
    void effect_cache(unsigned arena,uint8_t* memory,unsigned bytes);
    // Before playback, keep a complete IMA effect body in the existing arenas.
    // A small arena or a catalog without the effect can still stream normally.
    int pin_effect_body(uint32_t descriptor);
    // The loader owns the verified 16 KiB pages until playback closes. The
    // encoded block directory is relative to this audio bank in 1 KiB units.
    void effect_attacks(const uint16_t* blocks,const uint8_t* const* pages,unsigned count);
    unsigned attack_hits()const{return attack_hits_;}
    bool effect_range_cached(uint32_t file,unsigned bytes)const;
    unsigned cache_hits()const{return cache_hits_;}
    unsigned cache_reads()const{return cache_reads_;}
    unsigned cache_fast_hits()const{return cache_fast_hits_;}
private:
    struct Part {uint32_t offset,bytes,frames;};
    struct Clip {uint32_t descriptor,flags,group,channels;Part parts[2];uint32_t reserved[2];};
    struct Voice {
        Clip clip{};
        uint32_t position=0,age=0,hint_page=UINT32_MAX;
        unsigned part=0;
        int cache_page=-1;
        unsigned pcm_at=0,pcm_count=0;
        bool active=false;
    };
    struct EffectBlock {uint32_t offset=UINT32_MAX;int16_t samples[2048];};
    // Потоковое IMA: голос хранит 1 КиБ сжатого блока и состояние декодера, а кадры
    // раскодируются по месту смешения (до block) в общий малый буфер. Раскодированный
    // блок целиком (4–8 КиБ на голос) вытеснялся из кэша данных логикой и отрисовкой
    // между вызовами смешения и читался заново из PSRAM.
    struct ImaCursor {
        int32_t sample[2],index[2];
        uint16_t frame;              // следующий кадр блока (0 — кадр заголовка)
        uint8_t pending_at,pending_count;
        int16_t pending[16];         // недобранные кадры текущей группы из 8 кадров
    };
    struct ImaBlock {uint32_t offset=UINT32_MAX;ImaCursor cursor{};alignas(4) uint8_t data[1024];};
    static bool ima_begin(ImaCursor&,const uint8_t* data,unsigned channels);
    // До count кадров (по channels отсчётов) в out; меньше — только в конце блока.
    static unsigned ima_read(ImaCursor&,const uint8_t* data,unsigned channels,int16_t* out,unsigned count);
    bool ima_skip(ImaCursor&,const uint8_t* data,unsigned channels,unsigned frames);
    // Immutable encoded page (offset in bank), arena position and valid byte count.
    struct CacheEntry {uint32_t offset=0,bytes=0,at=0,filled=0,used=0;uint8_t arena=0;bool valid=false;};
    CacheEntry entries_[cache_entries];
    unsigned cache_slots_=0;
    unsigned pinned_first_=0,pinned_count_=0;
    struct Attack {uint16_t block,unit;};
    Attack attacks_[256]{};
    const uint8_t* attack_pages_[16]{};
    unsigned attack_count_=0,attack_hits_=0;
    void (*forget_)(uint32_t,unsigned)=nullptr;
    unsigned bad_blocks_=0,silenced_blocks_=0;uint32_t last_bad_file_=0;
    void drop_effect_page(uint32_t page);
    ResidentEffects* effect_decoders_=nullptr;
    struct WarmPart {uint32_t offset=0,frames=0;unsigned channels=0;int16_t* pages[8]{};};
    WarmPart warm_[4]{};
    unsigned warm_count_=0;
    uint32_t warm_frames_=0;
    void clear_warm();
    uint32_t resident_begin_=0,resident_end_=0;
    // Producer-side prefetch reads tags only. The audio task alone accesses
    // the arenas. Collisions fall back to the ordinary ahead request.
    std::atomic<uint32_t> filled_pages_[cache_entries]{};
    void reset_effect_cache();
    uint8_t* arena_[cache_arenas]{};unsigned arena_bytes_[cache_arenas]{},cache_hits_=0,cache_reads_=0,cache_fast_hits_=0;uint32_t cache_clock_=0;
    int cache_find(uint32_t offset,uint32_t bytes);
    void hint_effect_page(Voice& voice,uint32_t page);
    bool effect_read(Voice& voice,uint32_t offset,void* out,unsigned bytes);
    bool load_ima_effect(Voice&,ImaBlock&,uint32_t offset,unsigned frame);
    uint8_t* header_=nullptr;
    void* owned_flac_=nullptr;
    alignas(4) uint8_t input_[2048]{};
    alignas(4) int32_t decoded_[2048]{};
    alignas(4) int16_t effect_[block*2]{};
    // Только для Opus-эффектов (8 блоков, 32 КиБ PSRAM): start() выделяет их, если они есть в каталоге.
    EffectBlock* effect_blocks_=nullptr;
    ImaBlock ima_blocks_[8];
    ImaCursor music_cursor_{};
    unsigned music_block_at_=0;      // начало текущего блока музыки IMA в input_
    alignas(4) int16_t ima_scratch_[block*2];
    Voice music_,voices_[8];
    AssetReader reader_{};fx_flac_t* decoder_=nullptr;
    OggOpus opus_;
    uint32_t base_=0,bytes_=0,count_=0,clock_=0,file_at_=0,input_at_=0,input_bytes_=0;
    unsigned pcm_at_=0,pcm_count_=0;
    bool validated_=false,ima_music_=false,ima_effects_=false,opus_music_=false,opus_started_=false;
    uint32_t (*cycles_)()=nullptr;
    void (*effect_hint_)(uint32_t,unsigned)=nullptr;
    uint32_t input_cycles_=0;
    DecodeProfile decode_prof_{};
    DecodeProfile effect_prof_{};
    const char* error_="AUDIO NOT OPEN";
    bool fail(const char* text){error_=text;return false;}
    bool find_clip(uint32_t descriptor,Clip& result)const;
    bool lookup(uint32_t descriptor,Clip& result);
    bool read(uint32_t offset,void* data,unsigned bytes);
    void begin_music_part(unsigned part);
    bool decode();
    bool decode_music();
    bool decode_ima();
    bool advance(Voice& voice);
};
}
