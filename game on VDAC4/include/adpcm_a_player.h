// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include "ymfm_adpcm.h"
namespace mslug {
// Звук ADPCM-A YM2610 тем же движком ymfm, что и при сборке звукового банка.
// Банк собран без вклада ADPCM-A (ymfm_adpcm_a_mix_mask=0): сэмплы V-ROM
// (4 бита, ~18,5 кГц) играются здесь по записям драйвера Z80 в регистры
// 0x100..0x12F, а не едут с карты готовым PCM 44,1 кГц на каждый звук.
class AdpcmAPlayer final : public ymfm::ymfm_interface {
public:
    // Байт V-ROM по адресу; данные уже должны лежать в памяти.
    using Fetch=uint8_t(*)(void* context,uint32_t address);
    AdpcmAPlayer():engine_(*this,8){engine_.reset();}
    void source(Fetch fetch,void* context){fetch_=fetch;context_=context;}
    void reset(){engine_.reset();phase_=0;dirty_=true;}
    // reg — номер регистра порта B (0x00..0x2F, то есть 0x100..0x12F YM2610).
    void write(unsigned reg,uint8_t value){if(reg<0x30){engine_.write(reg,value);dirty_=true;}}
    // count отсчётов частоты OPNB (8 МГц/144 = 55555 Гц), стерео int32.
    // ADPCM-A тактуется каждый третий отсчёт, как в ym2610::clock_fm_and_adpcm.
    void render(int32_t* out,unsigned count);
    // Фаза такта ADPCM-A относительно отсчётов (0..2), для сверки со стендом.
    void phase(unsigned value){phase_=value%3;}
    uint8_t ymfm_external_read(ymfm::access_class,uint32_t address) override{return fetch_?fetch_(context_,address):0x80;}
private:
    ymfm::adpcm_a_engine engine_;
    Fetch fetch_=nullptr;void* context_=nullptr;
    unsigned phase_=0;
    // Выход меняется только на такте ADPCM-A и после записи в регистр: между ними повторяется.
    bool dirty_=true;int32_t last_[2]{};
};

// Живой ADPCM-A для игры: записи регистров по порядку, сэмплы V-ROM в
// постоянном кэше блоков по 2 КиБ (повторный звук не читается с карты) и
// вывод 44100 Гц с линейной интерполяцией из 55555 Гц.
class AdpcmAMixer {
public:
    static constexpr unsigned block_bytes=2048,rom_bytes=0x800000,rom_blocks=rom_bytes/block_bytes;
    // Источник блоков V-ROM: запрос без ожидания и готовые данные (или nullptr).
    struct Source {
        void* context=nullptr;
        // 2 — блок готов (view его отдаст), 1 — ждёт чтения, 0 — нет места/ошибка.
        int (*request)(void* context,uint32_t block)=nullptr;
        const uint8_t* (*view)(void* context,uint32_t block)=nullptr;
        // Отпустить все закрепления (скопированные блоки больше не нужны в общем кэше).
        void (*renew)(void* context)=nullptr;
    };
    AdpcmAMixer();
    void source(Source source){source_=source;}
    // Память под кэш сэмплов: несколько кусков (PSRAM бывает раздроблена).
    void memory(unsigned part,uint8_t* memory,unsigned bytes);
    void reset();
    // Запись драйвера в регистр порта B (0x00..0x2F); исполняется по порядку в pump().
    bool push(unsigned reg,uint8_t value);
    // Применить записи, чьи сэмплы уже в памяти. now_ms — для ограничения
    // ожидания данных: после 200 мс сэмпл звучит с тем, что успело прийти.
    void pump(uint32_t now_ms);
    // Добавить звук ADPCM-A в стерео float (уровень как у PCM 16 бит / 32768).
    void render(float* output,unsigned frames,float gain=1.0f);
    unsigned misses()const{return misses_;}
    unsigned loads()const{return loads_;}
    unsigned held_ms()const{return held_total_;}
    bool waiting()const{return holding_;}
    // Причины ожидания: блок не прочитан / нет места; включений по таймауту.
    unsigned wait_unread()const{return wait_unread_;}
    unsigned wait_full()const{return wait_full_;}
    unsigned timeouts()const{return timeouts_;}
    // Были ли блоки скопированы в свой кэш с прошлого вызова (их закрепления больше не нужны).
    bool take_copied(){bool c=copied_;copied_=false;return c;}
private:
    static constexpr unsigned parts=4,none=0xffff,queue=1024;
    AdpcmAPlayer player_;
    Source source_{};
    uint8_t* part_[parts]{};unsigned part_slots_[parts]{};
    unsigned slots_=0;
    uint16_t map_[rom_blocks];         // блок V-ROM -> место в кэше
    struct Slot {uint16_t block=0xffff;uint32_t busy_until=0,used=0;};
    Slot slot_[256];
    uint8_t* slot_data(unsigned slot);
    struct Write {uint8_t reg,value;};
    Write queue_[queue];unsigned head_=0,tail_=0;
    uint8_t regs_[0x30]{};
    uint32_t hold_since_=0;bool holding_=false,copied_=false;unsigned wait_unread_=0,wait_full_=0,timeouts_=0;
    uint32_t clock_=0;unsigned misses_=0,loads_=0,held_total_=0;
    int32_t prev_[2]{},cur_[2]{};uint32_t acc_=0;
    int32_t input_[2*64]{};unsigned buf_at_=0,buf_count_=0;
    // Что звучит сейчас: блоки сэмпла каждого канала и до какого момента.
    struct Channel {uint32_t first=1,last=0,until=0;};
    Channel channel_[6];
    bool protected_block(uint32_t block,uint32_t now_ms,uint32_t first,uint32_t last)const;
    bool resident(uint32_t first,uint32_t last,uint32_t now_ms,uint32_t busy_ms);
    static uint8_t fetch(void* context,uint32_t address);
};
}
