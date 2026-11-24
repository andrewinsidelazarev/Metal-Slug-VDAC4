"""Prepare PC synthesis helpers and a status-only ROM driver for the target."""
from prepare_roms import ROOT
from target_runtime import replace_once


def main():
    source=(ROOT/'third_party/metalslug/neogeorecomp/src/ym2610.cpp').read_text(encoding='utf-8')
    source=replace_once(source,'namespace {','extern "C" uint8_t ms_vrom_read8(uint32_t address);\nnamespace {')
    before='''        for (int i = 0; i < nvrom; i++) {
            if (address < vsize[i]) return vrom[i][address];
            address -= (uint32_t)vsize[i];
        }
        return 0;'''
    source=replace_once(source,before,'        return ms_vrom_read8(address);')
    source=replace_once(source,'void ym2610_reset(void) {','void ym2610_shutdown(void) { delete s_chip; s_chip = nullptr; }\n\nvoid ym2610_reset(void) {')
    out=ROOT/'build/target_runtime';out.mkdir(exist_ok=True,parents=True)
    names=('init','shutdown','reset','write','read','generate')
    defines='#ifdef MS_ASYNC_YM\n'+''.join(f'#define ym2610_{name} ms_chip_{name}\n' for name in names)+'#endif\n'
    source=defines+source
    (out/'target_ym2610.cpp').write_text(source,encoding='utf-8')
    audio=(ROOT/'third_party/metalslug/neogeorecomp/src/audio.c').read_text(encoding='utf-8')
    audio=replace_once(audio,'#include "ng_internal.h"','#include "ng_internal.h"\n#include "audio_events.h"')
    audio=replace_once(audio,'#include "z80.h"','#include "target_z80.h"')
    start=audio.index('#define SAMPLE_CLOCKS');end=audio.index('/* ---- YM2610: timers and status only ---- */',start)
    audio=audio[:start]+'static void generate_to_now(void) {}\n\n'+audio[end:]
    audio=replace_once(audio,'    s_samples_done = s_z80_clock / SAMPLE_CLOCKS;','')
    start=audio.index('size_t audio_take_samples(');end=audio.index('void audio_shutdown',start)
    audio=audio[:start]+'size_t audio_take_samples(int16_t* out,size_t n){(void)out;(void)n;return 0;}\n\n'+audio[end:]
    hook='''int64_t ms_sound_clock(void){return s_z80_clock;}
static void sound_dispatch(void){
    if(s_use_bios_rom)return;
    unsigned kind=0,descriptor=0;
    switch(s_z.pc){
    case 0x4fa3:kind=MS_AUDIO_MUSIC;break;
    case 0x5084:kind=MS_AUDIO_EFFECT;break;
    case 0x4c84:kind=MS_AUDIO_STOP_MUSIC;break;
    case 0x504e:kind=MS_AUDIO_STOP_EFFECTS;break;
    case 0x5210:kind=MS_AUDIO_STOP_GROUP;descriptor=s_z.c|((unsigned)s_z.b<<8);break;
    }
    if(kind==MS_AUDIO_MUSIC||kind==MS_AUDIO_EFFECT)
        descriptor=s_z.ix<0x8000?s_z.ix:s_bank[3]+(s_z.ix&0x3fff);
    if(kind)ms_audio_event(kind,descriptor,(uint32_t)(s_z80_clock/72));
}
'''
    audio=replace_once(audio,'void audio_sync(void) {',hook+'\nvoid audio_sync(void) {')
    # Пустой цикл M1 1E58: LD HL,F801 / 1E5B: LD A,(HL) / AND A / JP Z,1E5B (21 такт).
    # Целые проходы перематываются до ближайшего таймера YM, команды 68000
    # или конца отрезка; состояние Z80 после прохода известно точно.
    idle='''static int z80_idle_skip(int64_t target){
#if !defined(__XTENSA__)
    {static int off=-1;if(off<0)off=getenv("MS_Z80_NO_SKIP")!=NULL;if(off)return 0;}
#endif
    if(!s_idle_ok||s_use_bios_rom||s_z.pc!=0x1e5b||s_z.halted||s_z.iff_delay||s_z.nmi_pending||(s_ym.status&3)||
       s_z.h!=0xf8||s_z.l!=0x01||s_ram[1])return 0;
    int64_t limit=target;
    if(s_ym.ta_deadline<limit)limit=s_ym.ta_deadline;
    if(s_ym.tb_deadline<limit)limit=s_ym.tb_deadline;
    int64_t n=(limit-s_z80_clock)/21-1;
    if(n<=0)return 0;
    s_z.a=0;s_z.sf=0;s_z.zf=1;s_z.hf=1;s_z.pf=1;s_z.nf=0;s_z.cf=0;s_z.xf=0;s_z.yf=0;s_z.int_pending=0;
    s_z.r=(uint8_t)((s_z.r&0x80)|((s_z.r+3*n)&0x7f));s_z.mem_ptr=0x1e5b;
    s_z.cyc+=(unsigned long)(21*n);s_z80_clock+=21*n;
    return 1;
}
'''
    audio=replace_once(audio,'void audio_sync(void) {',idle+'\nvoid audio_sync(void) {')
    # Внутренний цикл: граница отрезка (таймеры YM, цель) считается один раз;
    # флаг прерывания меняется только таймерами и обращениями к портам YM.
    start=audio.index('    while (s_z80_clock < target) {\n        unsigned long before = s_z.cyc;')
    end=audio.index('    }\n',audio.index('        ym_update_timers();',start))+len('    }\n')
    audio=audio[:start]+'''    while (s_z80_clock < target) {
        if (s_z.pc == 0x1e5b && z80_idle_skip(target)) continue;
        int64_t limit = target;
        if (s_ym.ta_deadline < limit) limit = s_ym.ta_deadline;
        if (s_ym.tb_deadline < limit) limit = s_ym.tb_deadline;
        bool pending = (s_ym.status & 3) != 0;
        unsigned gen = s_port_gen;
        do {
            s_z.int_pending = pending;
            if (s_z.pc >= 0x4c84 && s_z.pc <= 0x5210) sound_dispatch();
            unsigned long before = s_z.cyc;
            z80_step(&s_z);
            s_z80_clock += (int64_t)(s_z.cyc - before);
            if (gen != s_port_gen) {
                /* Обращение к портам YM могло изменить таймеры или флаги. */
                ym_update_timers(); pending = (s_ym.status & 3) != 0; gen = s_port_gen;
                limit = target; if (s_ym.ta_deadline < limit) limit = s_ym.ta_deadline; if (s_ym.tb_deadline < limit) limit = s_ym.tb_deadline;
            }
        } while (s_z80_clock < limit && s_z.pc != 0x1e5b);
        if (s_z80_clock >= s_ym.ta_deadline || s_z80_clock >= s_ym.tb_deadline) ym_update_timers();
    }
'''+audio[end:]
    audio=replace_once(audio,'    s_m1 = m1; s_m1_size = m1_size; s_sm1 = sm1;',
        '    s_m1 = m1; s_m1_size = m1_size; s_sm1 = sm1;\n    {static const uint8_t loop[]={0x21,0x01,0xF8,0x7E,0xA7,0xCA,0x5B,0x1E};s_idle_ok=m1&&m1_size>0x1e60&&!memcmp(m1+0x1e58,loop,sizeof loop);}')
    audio=replace_once(audio,'static z80 s_z;','static z80 s_z;\nstatic int s_idle_ok;')
    audio=replace_once(audio,'static int s_idle_ok;','static int s_idle_ok;\nstatic unsigned s_port_gen;')
    audio=replace_once(audio,'    case 0x04: case 0x05: case 0x06: case 0x07:\n        ym_update_timers();\n        return ym_read(port & 3);',
        '    case 0x04: case 0x05: case 0x06: case 0x07:\n        ++s_port_gen;\n        ym_update_timers();\n        return ym_read(port & 3);')
    # Записи в порт B YM2610 (ADPCM-A) идут ещё и в живой проигрыватель ADPCM-A.
    audio=replace_once(audio,'    case 0x04: case 0x05: case 0x06: case 0x07:\n        ym_update_timers();\n        ym_write(port & 3, v);',
        '    case 0x04: case 0x05: case 0x06: case 0x07:\n        ++s_port_gen;\n        ym_update_timers();\n        ms_adpcm_port((unsigned)(port & 3), v);\n        ym_write(port & 3, v);')
    audio=replace_once(audio,'#include "ng_internal.h"','#include "ng_internal.h"\nvoid ms_adpcm_port(unsigned port, uint8_t value); /* живой ADPCM-A (audio.cpp) */')
    audio=replace_once(audio,'static uint8_t s_ram[0x800];','uint8_t ms_z80_ram[0x800];\n#define s_ram ms_z80_ram\nconst uint8_t* ms_z80_read_page[32];')
    audio=replace_once(audio,'static uint8_t z_read(void *u, uint16_t a) {','''/* Таблица страниц для быстрого чтения Z80; та же адресация, что у z_read. */
static void z80_map(void) {
    const uint8_t *r = rom();
    size_t size = rom_size();
    if (!r || !size || (size & 0x7FF)) { for (unsigned p = 0; p < 32; ++p) ms_z80_read_page[p] = ms_z80_ram; return; }
    for (unsigned p = 0; p < 16; ++p) ms_z80_read_page[p] = r + ((p * 0x800u) % size);
    for (unsigned p = 16; p < 24; ++p) ms_z80_read_page[p] = r + ((s_bank[3] + (p - 16) * 0x800u) % size);
    for (unsigned p = 24; p < 28; ++p) ms_z80_read_page[p] = r + ((s_bank[2] + (p - 24) * 0x800u) % size);
    for (unsigned p = 28; p < 30; ++p) ms_z80_read_page[p] = r + ((s_bank[1] + (p - 28) * 0x800u) % size);
    ms_z80_read_page[30] = r + (s_bank[0] % size);
    ms_z80_read_page[31] = ms_z80_ram;
}

static uint8_t z_read(void *u, uint16_t a) {''')
    audio=replace_once(audio,'        s_bank[w] = port_high(z) * unit[w];','        s_bank[w] = port_high(z) * unit[w];\n        z80_map();')
    audio=replace_once(audio,'    s_z.cyc = 0;\n','    s_z.cyc = 0;\n    z80_map();\n')
    audio=replace_once(audio,'\n}\n\nvoid audio_command(uint8_t cmd)',
        '\n    ms_audio_driver_state((uint32_t)(s_z80_clock/72),s_ram[5]);\n}\n\nvoid audio_command(uint8_t cmd)')
    # Журнал протокола стендов ПК в целевой код не переносится.
    import re
    audio=re.sub(r"\n\s*if \(bios != s_use_bios_rom\) sound_trace\([^;]*\);","",audio)
    audio=re.sub(r"\n[ \t]*sound_trace\('[CR]',[^;]*\);[ \t]*(?=\n)","",audio)
    audio=audio.replace(" sound_trace('Z',v);","")
    # Z80 отвязан от чтений ответа: при M1 Z80 пишет в ответ только 0, кроме
    # обмена после команды 1. Команды ставятся в очередь с тактом 68000 и
    # передаются Z80 в тот же такт, когда он исполняется одним куском.
    audio=replace_once(audio,'void audio_sync(void) {\n    int64_t target = ng_cycles / 3;','static void z80_run_to(int64_t target) {')
    audio=replace_once(audio,'\n    ms_audio_driver_state((uint32_t)(s_z80_clock/72),s_ram[5]);\n}\n\nvoid audio_command(uint8_t cmd) {\n    audio_sync();',
        '''
}

enum { MS_REPLY_FREE = 0, MS_REPLY_WAIT_ONE, MS_REPLY_WAIT_ZERO, MS_SOUND_MARK = 0x100 };
unsigned ms_sound_reply_warnings;
/* Очередь команд 68000 и меток конца кадра (однопоточная запись логикой).
 * Z80 потребляет её под замком: в задаче звука или, когда ответ нужен
 * точно, в самой логике. Реализация очереди и замка — у приложения. */
int  ms_sound_queue_push(int64_t cycle, unsigned value);
int  ms_sound_queue_pop(int64_t *cycle, unsigned *value);
void ms_sound_lock(void);
int  ms_sound_trylock(void);
void ms_sound_unlock(void);
int  ms_sound_async(void);
static void command_now(uint8_t cmd) {
    s_cmd = cmd;
    s_nmi_pending = 1;
    update_nmi();
}
/* Под замком: все записи очереди по порядку, каждая в свой такт. */
static unsigned audio_consume(void) {
    int64_t cycle; unsigned value, done = 0;
    while (ms_sound_queue_pop(&cycle, &value)) {
        ++done;
        z80_run_to(cycle / 3);
        if (value == MS_SOUND_MARK) ms_audio_driver_state((uint32_t)(s_z80_clock/72),s_ram[5]);
        else command_now((uint8_t)value);
    }
    return done;
}
static void audio_drain(int64_t cycles) {
    ms_sound_lock();
    audio_consume();
    z80_run_to(cycles / 3);
    ms_sound_unlock();
}
/* Задача звука: дорабатывает Z80 до последней опубликованной метки. */
void ms_sound_service(void) {
    ms_sound_lock();
    audio_consume();
    ms_sound_unlock();
}
/* Свободное ядро (логика в паузе до кадра): то же, если Z80 никто не держит. */
unsigned ms_sound_service_try(void) {
    if (!ms_sound_trylock()) return 0;
    unsigned done = audio_consume();
    ms_sound_unlock();
    return done;
}
static int audio_detached(void) { return !s_use_bios_rom && s_reply_mode == MS_REPLY_FREE && ms_sound_async(); }

void audio_sync(void) {
    if (audio_detached()) {
        while (!ms_sound_queue_push(ng_cycles, MS_SOUND_MARK)) audio_drain(ng_cycles);
        return;
    }
    audio_drain(ng_cycles);
    ms_audio_driver_state((uint32_t)(s_z80_clock/72),s_ram[5]);
}

static void audio_command_direct(uint8_t cmd) {
    audio_sync();''')
    audio=replace_once(audio,'uint8_t audio_reply(void) {\n    audio_sync();\n    return s_reply;\n}','''void audio_command(uint8_t cmd) {
    if (s_use_bios_rom) { audio_drain(ng_cycles); audio_command_direct(cmd); return; }
    while (!ms_sound_queue_push(ng_cycles, cmd)) audio_drain(ng_cycles);
    if (cmd == 1) s_reply_mode = MS_REPLY_WAIT_ONE;
}

uint8_t audio_reply(void) {
    if (s_use_bios_rom || s_reply_mode != MS_REPLY_FREE) {
        audio_drain(ng_cycles);
        if (s_reply_mode == MS_REPLY_WAIT_ONE && s_reply) s_reply_mode = MS_REPLY_WAIT_ZERO;
        else if (s_reply_mode == MS_REPLY_WAIT_ZERO && !s_reply) s_reply_mode = MS_REPLY_FREE;
    }
    return s_reply;
}''')
    audio=replace_once(audio,'    case 0x0C: s_reply = v; break;',
        '    case 0x0C:\n        if (!s_use_bios_rom && !s_reply_mode && v != s_reply) ++ms_sound_reply_warnings;\n        s_reply = v; break;')
    audio=replace_once(audio,'static z80 s_z;','static z80 s_z;\nstatic unsigned s_reply_mode;\nextern unsigned ms_sound_reply_warnings;')
    audio=audio.replace('ym2610_','ms_sound_status_')
    audio=audio.replace('void    ms_sound_status_generate(int16_t *out, size_t n);\n','')
    audio='// Target: original command/timer driver only; audio comes from offline FLAC/PCM.\n'+audio
    (out/'target_sound.c').write_text(audio,encoding='utf-8')


if __name__=='__main__':main()
