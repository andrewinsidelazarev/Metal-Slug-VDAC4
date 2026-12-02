// SPDX-License-Identifier: MIT
#include "port.h"
#include "object_hq.h"
#include "scene_bank_plan.h"
#include "demo_bank_plan.h"
#include "transition_banks.h"
#include "strip_index.h"
#include "build_id.h"
#ifndef MS_LINK_TRACE
#define MS_LINK_TRACE 0
#endif
#include "module_order.h"
#include "splash.h"
#include <cstdio>
#include <cstring>
#include <new>
const zm_core_t* ms_core;
std::atomic<bool> ms_running{false};
std::atomic<bool> ms_log_verbose{true};
std::atomic<uint32_t> ms_frames{0};
std::atomic<uint32_t> ms_level_position{0};
mslug::FileChannel ms_file;
mslug::Vdac4AssetWorker ms_assets;
MsSection ms_sections[MS_SECTION_LIMIT];
unsigned ms_section_count;
bool asset_read(void* context,uint32_t offset,uint8_t* out,unsigned bytes);
#ifdef MS_AUDIO_CORRUPT_TEST
bool corrupt_audio_read(void* context,uint32_t offset,uint8_t* out,unsigned bytes);
#endif
unsigned ms_packed_bank_count;
uint32_t ms_hq_info_at,ms_hq_info_crc,ms_hq_texture_at;
MsHqLayout ms_hq_layout{};
MsAttackPlan ms_attacks{};
uint32_t ms_resident_sfx_bytes,ms_resident_sfx_crc;
MsSection ms_pinned_prom{};
uint32_t ms_boot_banks[ms_boot_bank_limit];
unsigned ms_boot_bank_count;
SceneBankPlan ms_scene_bank_plan;
DemoBankPlan ms_demo_bank_plan;
TransitionBanks ms_transition_banks;
std::atomic<uint32_t> ms_attract_return{0}, ms_scene_entry{0};
std::atomic<uint32_t> ms_demo_bank_cue{0};
namespace {
zm_app_t app{};
mslug::Input input;
void* input_mutex;
void* configured;
std::atomic<unsigned> phase{0};
std::atomic<unsigned> code_loaded{0},code_requested{255};
constexpr unsigned code_order[]={MS_MODULE_BOOT_ORDER};
constexpr unsigned code_modules=sizeof code_order/sizeof code_order[0];  // 4, или 5 с MSCODE4
std::atomic<bool> finished{true};
std::atomic<uint32_t> native_pc{0};
std::atomic_flag fault_claim=ATOMIC_FLAG_INIT;
// Отказ code_ram (start): game_task сразу показывает его текстом вместо безымянного кода запуска.
const char* code_ram_error;
uint32_t package_bytes;
constexpr unsigned packed_background_directory=1280, packed_background_header=12, packed_background_row=12;
constexpr unsigned packed_background_limit=(2048-packed_background_directory-packed_background_header)/packed_background_row;
struct LegacyBackground { uint32_t raw, packed; uint16_t stored, stream; };
LegacyBackground packed_backgrounds[packed_background_limit];
mslug::PackedBankIndex packed_index{};
mslug::StripIndex strip_index{};
bool dense_index;
char error_text[96];
unsigned loading_shown; // РїРѕСЃР»РµРґРЅРµРµ РїРѕРєР°Р·Р°РЅРЅРѕРµ РґРµР»РµРЅРёРµ РїРѕР»РѕСЃС‹ Р·Р°РіСЂСѓР·РєРё
// Only game_task draws the loader. Keep its 8 KiB command workspace in the
// module's PSRAM BSS instead of reserving it on the task's internal stack.
alignas(4) uint32_t splash_list[sizeof(MS_SPLASH_DL)/sizeof(uint32_t)]{};
unsigned u16(const uint8_t* p) { return p[0]|unsigned(p[1])<<8; }
uint32_t u32(const uint8_t* p) { return u16(p)|uint32_t(u16(p+2))<<16; }
void w16(uint8_t* p,unsigned n) { p[0]=n;p[1]=n>>8; }
void w32(uint8_t* p,uint32_t n) { w16(p,n);w16(p+2,n>>16); }
uint32_t update_crc32(const uint8_t* data,unsigned bytes,uint32_t previous) {
    uint32_t crc=~previous;
    for(unsigned i=0;i<bytes;++i) {
        crc^=data[i];for(unsigned j=0;j<8;++j) crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));
    }
    return ~crc;
}
uint32_t crc32(const uint8_t* data,unsigned bytes){return update_crc32(data,bytes,0);}
bool read_packed_banks(const uint8_t* header,unsigned version,uint32_t raw_end,uint32_t packed_end) {
    ms_packed_bank_count=0;
    ms_attacks.count=0;
    const auto* directory=header+packed_background_directory;
    dense_index=version==5&&(!std::memcmp(directory,"MSZIP002",8)||!std::memcmp(directory,"MSZIP003",8)||!std::memcmp(directory,"MSZIP004",8));
    if(dense_index){
        if(ms_section_count<=MS_ZCOL)return false;
        const auto& objects=ms_sections[MS_HQ];
        const auto& columns=ms_sections[MS_ZCOL];
        const auto* attacks=directory+32;
        unsigned pages=0;
        if(!std::memcmp(attacks,"MSATK002",8)){
            const unsigned count=u32(attacks+8),bytes=ms_sections[MS_AUDIO].bytes;
            if(!count||count>MsAttackPlan::block_limit||raw_end>UINT32_MAX-32767)return false;
            pages=(count+15)/16;
            for(unsigned i=0;i<count;++i){
                const unsigned block=u16(attacks+12+2*i);
                if(block>=bytes/1024)return false;
                for(unsigned j=0;j<i;++j)if(ms_attacks.blocks[j]==block)return false;
                ms_attacks.blocks[i]=uint16_t(block);
            }
            for(unsigned i=0;i<pages;++i)ms_attacks.checksum[i]=u32(attacks+12+2*count+4*i);
            ms_attacks.offset=((raw_end+16383)&~16383u)+16384;
            ms_attacks.count=count;
        }
        if(!packed_index.load(directory,raw_end,packed_end,{objects.offset,objects.bytes},
                              {columns.offset,columns.bytes},ms_read,crc32,pages))return false;
        ms_packed_bank_count=packed_index.count();
        ms_core->log("MS ZLIB GPU catalog=%u appendedBytes=%u",ms_packed_bank_count,packed_end-raw_end);
        return true;
    }
    if(version!=5||std::memcmp(directory,"MSBGZ001",8))return raw_end==packed_end;
    const auto& graphics=ms_sections[MS_HQ];
    const unsigned count=u32(directory+8);
    const uint32_t packed_begin=(raw_end+16383)&~16383u;
    if(!count||count>packed_background_limit||graphics.bytes<32768||packed_begin<raw_end||
       packed_begin>=packed_end||(packed_end&16383))return false;
    uint32_t last_end=packed_begin;
    for(unsigned i=0;i<count;++i){
        const uint8_t* row=directory+packed_background_header+i*packed_background_row;
        LegacyBackground bank{u32(row),u32(row+4),uint16_t(u16(row+8)),uint16_t(u16(row+10))};
        if((bank.raw&32767)||bank.raw<graphics.offset||bank.raw-graphics.offset>graphics.bytes-32768||
           (i&&bank.raw<=packed_backgrounds[i-1].raw)||bank.packed<packed_begin||bank.packed>=packed_end||
           (bank.packed&511)||!bank.stream||(bank.stream&3)||bank.stored!=((unsigned(bank.stream)+511)&~511u)||
           bank.stored>16384-(bank.packed&16383)||bank.stored>packed_end-bank.packed)return false;
        packed_backgrounds[i]=bank;
        if(bank.packed+bank.stored>last_end)last_end=bank.packed+bank.stored;
    }
    if(packed_end-last_end>=16384)return false;
    ms_packed_bank_count=count;
    ms_core->log("MS ZLIB BG catalog=%u appendedBytes=%u",count,packed_end-raw_end);
    return true;
}
bool read_header() {
    alignas(4) uint8_t header[2048];
    if(!ms_read(0,header,sizeof header)) { ms_error("DAT HEADER READ");return false; }
    // Р’РµСЂСЃРёСЏ 3 вЂ” 11 СЂР°Р·РґРµР»РѕРІ; РІРµСЂСЃРёСЏ 4 РґРѕР±Р°РІР»СЏРµС‚ HOT Рё HOTIDX (СЃРµРєС‚РѕСЂС‹, Р·Р°РєСЂРµРїР»СЏРµРјС‹Рµ РІ РћР—РЈ Evo).
    unsigned version=u32(header+8),count=u32(header+16);
    if(std::memcmp(header,"MSVDAC4\0",8)||u32(header+12)!=2048||!((version==3&&count==11)||(version==4&&count==13)||
        (version==5&&(count==11||count==13||count==14||count==MS_SECTION_LIMIT)))) {
        ms_error("DAT FORMAT");return false;
    }
    ms_section_count=count;
    ms_resident_sfx_bytes=ms_resident_sfx_crc=0;
    uint32_t expected=u32(header+20);std::memset(header+20,0,4);
    if(crc32(header,sizeof header)!=expected) { ms_error("DAT HEADER CRC");return false; }
    if(version==5&&!std::memcmp(header+1056,"MSFXOP01",8)){
        ms_resident_sfx_bytes=u32(header+1064);ms_resident_sfx_crc=u32(header+1068);
        if(!ms_resident_sfx_bytes||ms_resident_sfx_bytes>2*1024*1024){ms_error("RESIDENT SFX SIZE");return false;}
    }
    static const char* names[]={"PROM","BIOS","FIXC","FIXB","ZOOM","M1","SM1","C4","ADPCM","HQ","AUDIO","HOT","HOTIDX","PROMZ","ZCOL"};
    static const uint32_t sizes[]={0x200000,0x20000,0x40000,0x40000,0x10000,0x20000,0x20000,0x1000000,0x800000};
    uint32_t end=2048;
    for(unsigned i=0;i<count;++i) {
        // MSWARM01 starts at byte 512 and the scene plan starts at byte 768.
        const uint8_t* row=header+(i==MS_ZCOL?1024:64+i*32);
        const char* name=version==5&&i==9?"NGPU":names[i];
        if(std::strncmp(reinterpret_cast<const char*>(row),name,16)||(i<9?u32(row+20)!=sizes[i]:u32(row+20)<2048)||
            u32(row+28)!=0||u32(row+16)%2048||u32(row+16)<end||u32(row+16)>package_bytes||
            u32(row+20)>package_bytes-u32(row+16)) { ms_error("DAT SECTION BOUNDS");return false; }
        ms_sections[i]={u32(row+16),u32(row+20),u32(row+24)};
        end=(ms_sections[i].offset+ms_sections[i].bytes+2047)&~2047u;
    }
    ms_pinned_prom={};
    if(version==5&&!std::memcmp(header+1072,"MSPRPIN1",8)){
        const auto& audio=ms_sections[MS_AUDIO];
        MsSection pin{u32(header+1080),u32(header+1084),u32(header+1088)};
        if(!ms_resident_sfx_bytes||pin.bytes<8192||pin.bytes>80*1024||(pin.offset&511)||
           pin.bytes>audio.bytes||pin.offset<audio.offset||pin.offset-audio.offset>audio.bytes-pin.bytes||
           u32(header+1092)!=ms_sections[MS_PROM].crc){ms_error("PINNED PROM BOUNDS");return false;}
        ms_pinned_prom=pin;
    }
    // Background strips are appended after the rest of the package (StripIndex): the package checks
    // below end where the strip table begins.
    const bool strips=version==5&&!std::memcmp(header+mslug::StripIndex::header_offset,"MSSTRP01",8);
    const uint32_t content_end=strips?u32(header+mslug::StripIndex::header_offset+8):package_bytes;
    if(content_end>package_bytes){ms_error("DAT STRIP BOUNDS");return false;}
    uint32_t packed_end=content_end;
    ms_hq_info_at=ms_hq_info_crc=ms_hq_texture_at=0;
    ms_hq_layout={};
    if(!std::memcmp(header+24,"MSHQ640B",8)){
        packed_end=u32(header+32);
        ms_hq_info_at=u32(header+36);ms_hq_texture_at=u32(header+40);ms_hq_info_crc=u32(header+44);
        if(version!=5||packed_end<end||packed_end>ms_hq_info_at||ms_hq_info_at-packed_end>=32768||
           (ms_hq_info_at&32767)||(ms_hq_texture_at&32767)||ms_hq_texture_at<ms_hq_info_at||
           ms_hq_texture_at-ms_hq_info_at!=mslug::ObjectHq::info_extent||ms_hq_texture_at>package_bytes||
           package_bytes-ms_hq_texture_at<mslug::ObjectHq::texture_bytes){
            ms_error("HQ ATLAS BOUNDS");return false;
        }
        auto& h=ms_hq_layout;
        uint8_t side[60];
        if(!ms_read(ms_hq_info_at+mslug::ObjectHq::info_bytes,side,sizeof side)){ms_error("HQ LAYOUT READ");return false;}
        h.columns=u32(header+48);h.parts=u32(header+52);h.strip_bytes=u32(header+56);h.hot_bytes=u32(header+60);
        h.crc=u32(side);h.cold_bytes=u32(side+4);h.colors=u32(side+8);h.variants=u32(side+12);h.palette_bytes=u32(side+16);
        h.palette_page=std::memcmp(side+20,"MSPAL16",8)==0?16384:32768;
        using HQ=mslug::ObjectHq;
        const uint64_t size=HQ::cells*4ull+24ull*h.columns+16ull*h.parts+64ull*h.colors+12ull*h.variants+h.hot_bytes;
        h.metadata_at=ms_hq_texture_at+HQ::texture_bytes;
        const uint64_t strip=h.metadata_at+((size+32767)&~32767ull);
        const uint64_t palette=strip+h.strip_bytes,cold=palette+h.palette_bytes;
        const uint64_t raw_end=cold+((uint64_t(h.cold_bytes)+2047)&~2047ull);
        uint64_t package_end=raw_end;
        if(!std::memcmp(header+1824,"MSFIXG01",8)){
            h.fix_index_at=u32(header+1832);h.fix_index_bytes=u32(header+1836);h.fix_index_crc=u32(header+1840);
            h.fix_at=u32(header+1844);h.fix_banks=u32(header+1848);
            if(!h.fix_index_bytes||h.fix_index_bytes>16384||!h.fix_banks||h.fix_banks>65535||
               h.fix_index_at!=((raw_end+32767)&~32767ull)||
               h.fix_at!=((uint64_t(h.fix_index_at)+h.fix_index_bytes+32767)&~32767ull)){
                ms_error("FIX OBJECT BOUNDS");return false;
            }
            package_end=uint64_t(h.fix_at)+uint64_t(h.fix_banks)*32768;
        }
        if(!h.columns||!h.parts||!h.hot_bytes||!h.cold_bytes||h.colors>32767||size>package_bytes||
           ((h.strip_bytes|h.palette_bytes)&32767)||package_end>content_end||content_end-package_end>=16384){
            ms_error("HQ MATERIAL BOUNDS");return false;
        }
        h.metadata_bytes=uint32_t(size);h.strip_at=uint32_t(strip);h.palette_at=uint32_t(palette);h.cold_at=uint32_t(cold);
        if(!std::memcmp(side+28,"MSTILE01",8)){
            h.sprite_index_at=u32(side+36);h.sprite_index_bytes=u32(side+40);h.sprite_index_crc=u32(side+44);
            h.sprite_pages=u32(side+48);h.sprite_cells=u32(side+52);h.sprite_banks=u32(side+56);
            const uint64_t first=uint64_t(h.sprite_index_at)+((uint64_t(h.sprite_index_bytes)+32767)&~32767ull);
            if(!h.sprite_pages||h.sprite_pages>512||!h.sprite_cells||h.sprite_cells>65535||
               !h.sprite_banks||h.sprite_banks>65535/29||h.sprite_cells>h.sprite_banks*29||
               h.sprite_index_bytes!=HQ::sprite_index_bytes(h.sprite_pages,h.sprite_cells)||
               (h.sprite_index_at&32767)||h.sprite_index_at<strip||first+uint64_t(h.sprite_banks)*32768!=palette){
                ms_error("HQ SPRITE ATLAS BOUNDS");return false;
            }
            h.sprite_at=uint32_t(first);
        }
    }
    // HQ material cannot be streamed from SD at frame rate (about 2 MB of
    // textures per scene against <1 MB/s; on the board frames waited
    // 150-660 ms for banks and RAM_G deadlocked). The game draws the native
    // NGPU forms on the same 640x480 canvas instead. The DAT layout is still
    // validated above, so packed_end and the appended material stay intact.
    constexpr bool use_hq_material=false;
    if(!use_hq_material&&ms_hq_texture_at){
        ms_core->log("MS HQ material present, disabled: native NGPU forms on 640x480");
        ms_hq_info_at=ms_hq_info_crc=ms_hq_texture_at=0;ms_hq_layout={};
    }
    if(!read_packed_banks(header,version,end,packed_end)){
        ms_error("DAT LENGTH OR ZLIB DIRECTORY");return false;
    }
    if(!strip_index.load(header,package_bytes,ms_read,crc32,ms_alloc,ms_core->free)){ms_error("DAT STRIP INDEX");return false;}
    if(strip_index.count())ms_core->log("MS STRIPS count=%u indexBytes=%u payload=%08X",strip_index.count(),strip_index.memory_bytes(),strip_index.payload());
    ms_boot_bank_count=0;
    const auto* warm=header+512;
    if(version==5&&!std::memcmp(warm,"MSWARM01",8)){
        unsigned n=u32(warm+8);
        const auto& graphics=ms_sections[MS_HQ];
        if(n>ms_boot_bank_limit||graphics.bytes<32768){ms_error("DAT PREFETCH FORMAT");return false;}
        for(unsigned i=0;i<n;++i){
            uint32_t file=u32(warm+12+4*i);
            if((file&32767)||file<graphics.offset||file-graphics.offset>graphics.bytes-32768){ms_error("DAT PREFETCH BANK");return false;}
            ms_boot_banks[i]=file;
        }
        ms_boot_bank_count=n;
    }
    ms_scene_bank_plan=SceneBankPlan{};
    if(version==5&&!ms_scene_bank_plan.read(header,ms_sections[MS_HQ].offset,ms_sections[MS_HQ].bytes)){
        ms_error("DAT SCENE PLAN FORMAT");return false;
    }
    ms_attract_return.store(0,std::memory_order_relaxed);
    ms_scene_entry.store(0,std::memory_order_relaxed);
    ms_transition_banks={};
    const auto& graphics=ms_sections[MS_HQ];
    if(version==5&&!ms_transition_banks.read(header,graphics.offset,graphics.bytes,graphics.crc)){
        ms_error("DAT TRANSITION BANKS");return false;
    }
    ms_demo_bank_plan=DemoBankPlan{};
    ms_demo_bank_cue.store(0,std::memory_order_relaxed);
    if(version==5&&!ms_demo_bank_plan.read(header,count>MS_ZCOL?ms_sections[MS_ZCOL].bytes:0)){
        ms_error("DAT DEMO PLAN FORMAT");return false;
    }
    return true;
}
uint32_t* hot_index;
// HOTIDX: РёСЃС…РѕРґРЅС‹Рµ РЅРѕРјРµСЂР° СЃРµРєС‚РѕСЂРѕРІ СЂР°Р·РґРµР»Р° HOT РїРѕ РІРѕР·СЂР°СЃС‚Р°РЅРёСЋ. РљР°РЅР°Р» С„Р°Р№Р»РѕРІ
// С‡РёС‚Р°РµС‚ СЌС‚Рё СЃРµРєС‚РѕСЂС‹ РёР· HOT, Р° Z80 РїРѕР»СѓС‡Р°РµС‚ РєРѕРјР°РЅРґСѓ E8 Р·Р°РєСЂРµРїРёС‚СЊ HOT РІ РћР—РЈ Evo.
bool hot_open() {
    if(ms_section_count<13)return true;
    const auto& index=ms_sections[MS_HOTIDX];const auto& hot=ms_sections[MS_HOT];
    unsigned count=index.bytes/4;
    if((index.bytes&3)||hot.bytes!=count*512||(hot.offset&16383)) { ms_error("DAT HOT FORMAT");return false; }
    hot_index=static_cast<uint32_t*>(ms_alloc(index.bytes));
    if(!hot_index||!ms_read(index.offset,hot_index,index.bytes)) { ms_error("DAT HOT INDEX");return false; }
    if(crc32(reinterpret_cast<const uint8_t*>(hot_index),index.bytes)!=index.crc) { ms_error("DAT HOT INDEX CRC");return false; }
    for(unsigned i=1;i<count;++i)if(hot_index[i]<=hot_index[i-1]) { ms_error("DAT HOT ORDER");return false; }
    ms_file.hot_map(hot_index,count,hot.offset);
    uint8_t pin[8];w32(pin,hot.offset);w32(pin+4,hot.bytes);
#ifndef MS_HOT_PIN
#define MS_HOT_PIN 1
#endif
    // MS_HOT_PIN=0: HOT не закрепляется, и вся память Evo работает общим кэшем недавних страниц.
    if(MS_HOT_PIN)ms_core->event(0xe8,pin,sizeof pin,0);
    ms_core->log("MS HOT %u sectors (%u KiB) Evo pin %s",count,hot.bytes/1024,MS_HOT_PIN?"requested":"off");
    return true;
}
// The firmware flash cache is smaller than all four code ELFs. The host
// uploads one ELF, waits for its relocation, then may evict its flash copy.
void load_modules() {
    while(ms_running.load()&&code_loaded.load()<code_modules) {
        unsigned next=code_requested.load(std::memory_order_acquire);
        if(next<code_modules) {
            if(next!=code_loaded.load()) {ms_error("CODE MODULE SEQUENCE");break;}
            if(!ms_module_open(code_order[next])) break;
            code_loaded.store(next+1,std::memory_order_release);
            code_requested.store(255,std::memory_order_release);
        } else ms_core->signal_wait(configured,10);
    }
}
// Модули MSCODE открываются в своей задаче со стеком во внутренней памяти (k28): module_open нового модуля
// пишет его во флеш-кэш прошивки на стеке вызывающей задачи, а пока flash пишется, кэш выключен и стек в
// PSRAM недоступен (плата 0.1.188: assert spi_flash_disable_interrupts_caches_and_other_cpu в zm-app, когда
// модули k28 впервые клались в кэш). Задача кончается после последнего модуля, ядро снимает её само
// (прошивка 0.1.152+); её внутренняя память возвращается до старта игры.
std::atomic<bool> modules_finished{false};
void module_task(void*) {
    load_modules();
    modules_finished.store(true,std::memory_order_release);
}
void game_task(void*) {
    // The mixer task starts first (its stack is in PSRAM: ZM_TASK_STACK_PSRAM_FIRST).
    if(code_ram_error) ms_error(code_ram_error);
    else ms_audio_reserve();
    modules_finished.store(false);
    // Самый большой кусок внутренней памяти на плате ~7,5 КБ: стек пробуется от большего к меньшему.
    static const unsigned module_stacks[]={7168,6144,4096};
    unsigned module_stack=0;
    for(unsigned bytes:module_stacks)
        if(ms_core->task_start(module_task,nullptr,bytes,3,1)==ZM_OK){module_stack=bytes;break;}
    if(module_stack){
        ms_core->log("MS MODULES task stack %u bytes (internal)",module_stack);
        while(ms_running.load()&&!modules_finished.load(std::memory_order_acquire))ms_core->signal_wait(configured,10);
    }else{
        // Без внутренней памяти: как раньше, на стеке этой задачи (годится, если модули уже в кэше).
        ms_core->log("MS MODULES no internal stack, loading on the game task");
        load_modules();
    }
    while(ms_running.load() && !phase.load()) ms_core->signal_wait(configured,10);
    if(ms_running.load() && code_loaded.load()==code_modules && read_header() && hot_open()) {
        // Optional: the same DAT on the ESP's USB drive. Here, not inside read_header (its 2 KiB header on the stack).
        ms_usb_open(package_bytes);
        if(!ms_ft_attach()) ms_error("FT812 HANDOVER");
        else if(ms_gpu_prepare()) {
            // 32 блока: окно музыки IMA (16, при сдвиге старое и новое вместе — 24) и страницы эффектов.
            const unsigned input_blocks=ms_resident_sfx_bytes?32:128;
#ifdef MS_AUDIO_CORRUPT_TEST
            const mslug::AssetReader asset_reader{&ms_file,corrupt_audio_read};
#else
            const mslug::AssetReader asset_reader{&ms_file,asset_read};
#endif
            // With the USB drive the worker reads it (data_read on its stack): 12 KiB in PSRAM instead of 4 KiB internal.
            const uint32_t worker_stack=ms_usb_active()?12288u|ZM_TASK_STACK_PSRAM_FIRST:4096u;
            bool started=ms_assets.start(ms_core,package_bytes,asset_reader,input_blocks,0,{nullptr,ms_gpu_asset_step,ms_core0_rest_assets,MS_LINK_TRACE?ms_trace_idle:nullptr,ms_bank_wait_urgent},worker_stack);
            if(!started) ms_error("ASSET WORKER MEMORY");
            else if(ms_logic_prepare()==ZM_OK && ms_game() && ms_running.load()) ms_error("GAME STOPPED");
        }
    }
    ms_running.store(false);ms_file.cancel();ms_logic_join();ms_audio_join();ms_assets.stop();ms_object_usb_stop();ms_usb_close();
    ms_file.hot_map(nullptr,0,0);if(hot_index){ms_core->free(hot_index);hot_index=nullptr;}
    strip_index.close(ms_core->free);
    ms_modules_close();
    ms_wram_release();
    if(ms_core->pcm_close) ms_core->pcm_close();
    ms_gpu_close();
    if(phase.load()!=255) phase.store(3);
    finished.store(true,std::memory_order_release);
}
int start(const zm_core_t* core) {
    if(!finished.load()) return ZM_BUSY;
    if(!core || core->abi_major!=1 || core->size<offsetof(zm_core_t,link_media)+sizeof(core->link_media) ||
       !core->ft_open || !core->ft_write || !core->ft_read || !core->task_start ||
       !core->mutex_create || !core->signal_create) return ZM_ERROR;
    ms_core=core;
    core->log("MS BUILD %08X",unsigned(MS_APP_BUILD));
    code_ram_error=ms_code_ram_reserve(core);
    // ОЗУ 68000 (64 КБ) и кэш строк ПЗУ (4 КБ) — тоже здесь, сразу за code_ram и до задач: 64 КБ подряд
    // ещё есть, а картина внутренней памяти складывается до сетевой нагрузки (совет прошивки 0.1.157).
    ms_wram_reserve();
    {
        // Кэш ESP32-S3 так, как его настроила прошивка: EXTMEM_ICACHE_CTRL
        // (размер бит 2, строка бит 3, пути бит 1) и EXTMEM_DCACHE_CTRL
        // (размер бит 2, строка биты 4:3).
        const uint32_t ic=*reinterpret_cast<const volatile uint32_t*>(0x600C4060);
        const uint32_t dc=*reinterpret_cast<const volatile uint32_t*>(0x600C4000);
        core->log("MS CACHE I %uKB line %uB %u-way; D %uKB line %uB",(ic>>2&1)?32u:16u,(ic>>3&1)?32u:16u,
                  (ic>>1&1)?8u:4u,(dc>>2&1)?64u:32u,16u<<((dc>>3)&3));
    }
    ms_file.~FileChannel();new(&ms_file) mslug::FileChannel();
    ms_assets.~Vdac4AssetWorker();new(&ms_assets) mslug::Vdac4AssetWorker();
    input=mslug::Input{};error_text[0]=0;package_bytes=0;fault_claim.clear();loading_shown=0;
    ms_running.store(true);ms_frames.store(0);native_pc.store(0);phase.store(0);finished.store(false);
    code_loaded.store(0);code_requested.store(255);
    input_mutex=core->mutex_create();configured=core->signal_create();
    if(!input_mutex||!configured) { ms_running=false;finished=true;ms_wram_release();return ZM_NO_MEMORY; }
    if(core->link_media && core->link_media(0x31,0x31)!=ZM_OK) { ms_running=false;finished=true;ms_wram_release();return ZM_ERROR; }
    // Стек отрисовки — сразу в PSRAM, как у микшера и логики: после куска code_ram внутреннего ОЗУ на плате
    // 0.1.158 ~12 КБ, это запас прошивки (Wi-Fi, обмен с Evo, DMA). Flash ESP задача не пишет.
    // 12 KiB: with the USB drive this task also runs data_open/data_read (firmware code on our stack) while loading.
    constexpr unsigned render_stack=12288;
    const int result=core->task_start(game_task,nullptr,render_stack|ZM_TASK_STACK_PSRAM_FIRST,3,1);
    if(result!=ZM_OK) {
        core->log("MS RENDER task start failed rc=%d stack=%u",result,render_stack);
        ms_running=false;finished=true;ms_wram_release();
    }
    return result;
}
void stop() {
    ms_running.store(false);ms_file.cancel();
    if(configured) ms_core->signal_give(configured);
    while(!finished.load(std::memory_order_acquire)) ms_core->delay(1);
}
int command(uint8_t cmd,const uint8_t* p,uint16_t n) {
    if(cmd==0x71||cmd==0x31) return ms_file.fragment(p,n);
    if(cmd==0x77)return ms_file.graphics_reply(p,n);
    uint8_t ok=0;
    if(cmd==0x78) {
        ok=255;
        if(ms_running.load()&&p&&n==1&&p[0]<code_modules) {
            unsigned loaded=code_loaded.load(std::memory_order_acquire);
            if(p[0]<loaded) ok=1;
            else if(p[0]==loaded) {
                // Repeated polls are idempotent while module_open is running.
                unsigned expected=255;
                if(code_requested.compare_exchange_strong(expected,unsigned(p[0]))) ms_core->signal_give(configured);
                ok=0;
            }
        }
        return ms_core->reply(0xf8,&ok,1);
    }
    if(cmd==0x70) {
        if(p && n==14 && p[13]==0 && !std::memcmp(p+4,"MSLUG.DAT",9) && u32(p)>=2048) {
            if(!phase.load() && ms_file.start(ms_core,u32(p))) {package_bytes=u32(p);ok=1;}
            else if(phase.load()!=255 && package_bytes==u32(p)) ok=1;
        }
        int result=ms_core->reply(0xf0,&ok,1);
        if(ok&&result==ZM_OK&&!phase.load()) {phase.store(1);ms_core->signal_give(configured);}
        return result;
    }
    if(cmd==0x75) {
        ms_core->mutex_lock(input_mutex);ok=input.packet(p,n,ms_core->millis());bool exit=input.wants_exit();ms_core->mutex_unlock(input_mutex);
        if(exit) { ms_running.store(false);ms_file.cancel();ms_core->signal_give(configured); }
        return ms_core->reply(0xf5,&ok,1);
    }
    if(cmd==0x7a) {
        uint8_t id[9]={'M','S','L','G',uint8_t(phase.load())};w32(id+5,MS_APP_BUILD);
        return ms_core->reply(0xfa,id,sizeof id);
    }
    if(cmd==0x73) {
        uint8_t status[104]={uint8_t(phase.load()),1};w32(status+2,ms_frames.load());unsigned bytes=6;
        if(phase.load()==255) {unsigned length=std::strlen(error_text)+1;std::memcpy(status+6,error_text,length);bytes+=length;}
        int result=ms_core->reply(0xf3,status,uint16_t(bytes));
        if(result==ZM_OK&&finished.load()&&ms_core->app_done) ms_core->app_done();
        return result;
    }
    return ZM_ERROR;
}
}
const mslug::PackedBankIndex* ms_packed_index(){return dense_index&&ms_packed_bank_count?&packed_index:nullptr;}
const mslug::StripIndex* ms_strip_index(){return strip_index.count()?&strip_index:nullptr;}
bool ms_packed_bank(uint32_t file,mslug::PackedBank& bank) {
    // A background strip's RAM_G key is the DAT offset of its stream.
    if(strip_index.contains(file)){
        const auto* e=strip_index.at(file);
        if(!e)return false;
        bank={e->at,(e->stream+511u)&~511u,e->stream,e->pages*512u};
        return true;
    }
    if(dense_index)return packed_index.find(file,bank);
    unsigned first=0,last=ms_packed_bank_count;
    while(first<last){
        const unsigned mid=first+(last-first)/2;
        if(packed_backgrounds[mid].raw<file)first=mid+1;
        else last=mid;
    }
    if(first==ms_packed_bank_count||packed_backgrounds[first].raw!=file)return false;
    const auto& legacy=packed_backgrounds[first];
    bank={legacy.packed,legacy.stored,legacy.stream};
    return true;
}
void* ms_alloc(unsigned bytes) { return ms_core->alloc(bytes,ZM_MEM_PSRAM); }
#ifdef MS_AUDIO_CORRUPT_TEST
// Проверка в эмуляторе (idf.py -D MS_AUDIO_CORRUPT_TEST=1): после 3000 кадров логики каждое 25-е чтение кэша
// блоков в звуковой области портит заголовок первого блока IMA в нём, как искажённый медиаблок линии Z80→ESP.
// Каждое 4-е такое портит и следующее чтение того же блока: путь «тишина вместо блока».
bool corrupt_audio_read(void* context,uint32_t offset,uint8_t* out,unsigned bytes){
    if(!asset_read(context,offset,out,bytes))return false;
    static unsigned reads=0,injected=0;static uint32_t sticky=UINT32_MAX;
    const uint32_t from=ms_sections[MS_AUDIO].offset,to=from+ms_sections[MS_AUDIO].bytes;
    if(offset<from||offset>=to||ms_frames.load()<3000)return true;
    if(sticky!=UINT32_MAX&&sticky>=offset&&sticky+4<=offset+bytes){
        out[sticky-offset+3]=0x5A;
        ms_core->log("MS TEST corrupt again file=%08X",unsigned(sticky));
        sticky=UINT32_MAX;return true;
    }
    if(++reads%25)return true;
    const uint32_t first=from+((offset-from+1023)/1024)*1024;
    if(first+4>offset+bytes)return true;
    out[first-offset+3]=0x5A;
    if(++injected%4==0)sticky=first;
    ms_core->log("MS TEST corrupt file=%08X sticky=%u",unsigned(first),unsigned(sticky==first));
    return true;
}
#endif
bool ms_load_attack_page(unsigned page,uint8_t* destination){
    return page<(ms_attacks.count+15)/16&&
        ms_file.read(ms_attacks.offset+page*16384,destination,16384)&&
        crc32(destination,16384)==ms_attacks.checksum[page];
}
uint32_t ms_crc32(const uint8_t* data,unsigned bytes,uint32_t previous){return update_crc32(data,bytes,previous);}
// The USB drive's copy of the DAT first (when it is in use), else the Z80 program; a failed USB read falls back.
bool ms_read(uint32_t offset,void* out,unsigned bytes) {
    return ms_running.load()&&(ms_usb_read(offset,out,bytes)||ms_file.read(offset,out,bytes));
}
// Reader of the asset worker (sound and its other block reads): the USB drive, else the Z80 program.
bool asset_read(void* context,uint32_t offset,uint8_t* out,unsigned bytes){
    return ms_usb_read(offset,out,bytes)||mslug::FileChannel::read_callback(context,offset,out,bytes);
}
void ms_error(const char* message) {
    if(phase.load()==255 || !ms_running.load()) return;
    if(fault_claim.test_and_set(std::memory_order_acq_rel)) return;
    std::snprintf(error_text,sizeof error_text,"%s",message);
    ms_core->log("Metal Slug: %s",message);phase.store(255,std::memory_order_release);ms_running.store(false);ms_file.cancel();
}
extern "C" void ms_native_fault(uint32_t pc) { char text[64];std::snprintf(text,sizeof text,"NATIVE PC %06X",unsigned(pc));ms_error(text); }
extern "C" void ms_native_checkpoint(uint32_t pc) {native_pc.store(pc,std::memory_order_relaxed);}
uint32_t ms_boot_pc() {return native_pc.load(std::memory_order_relaxed);}
extern "C" void ms_z80_fault(const char* message,unsigned value) {char text[64];std::snprintf(text,sizeof text,message,value);ms_error(text);}
extern "C" void ms_video_fault(const char* text) { ms_error(text); }
void ms_service() {
    // As in R-Type, yield to the lower-priority LINK receiver only while an
    // actual file reply is pending. Pure RAM_G cache hits do not need it.
    if(!ms_file.pending())return;
    static uint32_t last;uint32_t now=ms_core->millis();
    if(now-last>=3){ms_core->delay(1);last=ms_core->millis();}
}
mslug::Controls ms_input(bool playing) {
    ms_core->mutex_lock(input_mutex);auto result=input.sample(playing,ms_core->millis());ms_core->mutex_unlock(input_mutex);
    return result;
}
bool ms_ft_write(uint32_t at,const void* data,unsigned bytes) {
    if((at|bytes|uintptr_t(data))&3) {
        char error[80];std::snprintf(error,sizeof error,"FT ALIGN %06X PTR %08X LEN %u",unsigned(at),unsigned(uintptr_t(data)),bytes);
        ms_error(error);return false;
    }
    const auto* words=static_cast<const uint32_t*>(data);
    while(bytes&&ms_running.load()) {
        unsigned length=bytes>4096?4096:bytes;
        if(ms_core->ft_write(at,words,length/4)!=ZM_OK) {ms_error("FT812 WRITE");return false;}
        words+=length/4;bytes-=length;at+=length;ms_service();
    }
    return !bytes;
}
bool ms_wait_swap() {
    uint32_t began=ms_core->millis(),busy;
    while(ms_running.load()) {
        if(ms_core->ft_read(0x302054,&busy)!=ZM_OK) return false;
        if(!busy) return true;
        if(uint32_t(ms_core->millis()-began)>2000) return false;
        ms_core->delay(1);
    }
    return false;
}
bool ms_loading(unsigned units,const char* caption) {
    if(!ms_wait_swap()) {ms_error("LOADER SWAP TIMEOUT");return false;}
    auto& list=splash_list;std::memcpy(list,MS_SPLASH_DL,sizeof list);
    // РџРѕР»РѕСЃР° РїРѕРєР°Р·С‹РІР°РµС‚ СЃРґРµР»Р°РЅРЅСѓСЋ СЂР°Р±РѕС‚Сѓ Рё РЅР°Р·Р°Рґ РЅРµ РёРґС‘С‚.
    if(units<loading_shown)units=loading_shown;
    // Р–СѓСЂРЅР°Р» СЃ РјРµС‚РєР°РјРё РІСЂРµРјРµРЅРё РїР»Р°С‚С‹ вЂ” РїРѕ РЅРµРјСѓ СѓС‚РѕС‡РЅСЏСЋС‚СЃСЏ РґРѕР»Рё СЌС‚Р°РїРѕРІ.
    if(units!=loading_shown)ms_core->log("MS LOAD %u %s",units,caption?caption:"");
    loading_shown=units;
    unsigned width=units>368?736:units*2;list[MS_SPLASH_FILL]=0x1c000010u|(width<<12);
    if(!caption)caption=units>=MS_LOAD_GRAPHICS?"LOADING GRAPHICS":"LOADING MSLUG.DAT";
    for(unsigned pass=0;pass<MS_SPLASH_TEXT_PASSES;++pass) {
        const char* cursor=caption;
        for(unsigned i=0;i<MS_SPLASH_TEXT_SLOTS;++i) {
            unsigned ch=*cursor?static_cast<unsigned char>(*cursor++):32;
            if(ch>127)ch=32;
            list[MS_SPLASH_TEXT+pass*MS_SPLASH_TEXT_STRIDE+i*2]=0x01000000u|uint32_t(MS_SPLASH_FONT+ch*8);
        }
    }
    uint32_t swap=2;
    return ms_ft_write(0x300000,list,sizeof list)&&ms_ft_write(0x302054,&swap,4);
}
void ms_set_playing() { phase.store(2); }
extern "C" int main(int argc,char* argv[]) {
    if(argc<3) return 0;
    app.size=sizeof(app);app.abi_major=1;app.abi_minor=13;
    app.name="Metal Slug VDAC4";app.version="0.1";app.command_first=0x31;app.command_last=0x7a;
    app.start=start;app.stop=stop;app.command=command;
    *reinterpret_cast<const zm_app_t**>(argv[2])=&app;return 1;
}
