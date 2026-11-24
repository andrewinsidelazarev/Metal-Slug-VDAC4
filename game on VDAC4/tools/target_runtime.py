"""Prepare the Neo Geo memory bus with a bounded streamed program ROM."""
from pathlib import Path
from prepare_roms import ROOT


def replace_once(text, before, after):
    if text.count(before) != 1:
        raise RuntimeError('Upstream bus changed; review target memory mapping')
    return text.replace(before, after)


def main():
    path = ROOT / 'third_party/metalslug/neogeorecomp/src/bus.c'
    bus = path.read_text(encoding='utf-8')
    at = bus.index('static uint8_t *prom_page(')
    end = bus.index('void bus_select_bios_vectors(', at)
    bus = bus[:at] + '''extern void ms_prom_attach(uint8_t* data, size_t bytes);
extern uint8_t ms_prom_read8(uint32_t index);
extern uint16_t ms_prom_read16(uint32_t index);
extern uint8_t ms_bios_read8(uint32_t address);
extern void ms_prom_mapping_changed(void);
static uint8_t* prom_page(uint32_t page) { (void)page; return NULL; }
static void map_bank(void) {
    for (unsigned p = 0x20; p < 0x30; ++p) R()[p] = NULL;
    ms_prom_mapping_changed();      /* the ROM line cache maps 68000 addresses through the bank */
}
static uint32_t prom_index(uint32_t a) {
    if (a < 0x100000) {
        uint32_t fixed = s_board.prom_size < 0x100000 ? s_board.prom_size : 0x100000;
        return (fixed&(fixed-1))?a%fixed:a&(fixed-1);
    }
    if (s_board.prom_size <= 0x100000) {
        uint32_t span=s_board.prom_size;
        return (span&(span-1))?(a-0x200000)%span:(a-0x200000)&(span-1);
    }
    uint32_t span=s_board.prom_size-0x100000,value=s_bank+a-0x200000;
    return 0x100000+((span&(span-1))?value%span:value&(span-1));
}
/* Program ROM index behind a 68000 address, or ~0 where the bus answers otherwise
   (vector page, RAM, devices): only these addresses enter the ROM line cache. */
uint32_t bus_prom_index(uint32_t a) {
    if (a < 0x80 || !(a < 0x100000 || (a >= 0x200000 && a < 0x300000))) return 0xFFFFFFFFu;
    return prom_index(a);
}
''' + bus[end:]
    # The 68000 work RAM may live in internal SRAM (bus_use_wram before bus_init): in PSRAM it
    # was a fifth of the logic's D-cache misses. The .bss copy stays as the fallback.
    bus = replace_once(bus, 'static uint8_t s_wram[0x10000];', '''static uint8_t s_wram_bss[0x10000];
static uint8_t *s_wram = s_wram_bss;''')
    bus = replace_once(bus, 'uint8_t *bus_wram(void) { return s_wram; }', '''uint8_t *bus_wram(void) { return s_wram; }
void bus_use_wram(uint8_t *ram) {
    uint8_t *next = ram ? ram : s_wram_bss;
    if (next != s_wram) memcpy(next, s_wram, 0x10000);
    for (uint32_t p = 0x10; p < 0x20; p++) {
        if (ng_rmap[p] == s_wram) ng_rmap[p] = next;
        if (ng_wmap[p] == s_wram) ng_wmap[p] = next;
    }
    s_wram = next;
}''')
    bus = replace_once(bus, '    R()[0] = bios ? s_vec_page : prom_page(0);', '    R()[0] = NULL;')
    bus = replace_once(bus, 'ng_rmap[p] = s_board.bios + ((p & 1) << 16);',
                       'ng_rmap[p] = s_board.bios ? s_board.bios + ((p & 1) << 16) : NULL;')
    bus = replace_once(bus, 'uint16_t bus_peek16(uint32_t a) {', '''uint16_t bus_peek16(uint32_t a) {
    if ((a & 0xf00000) == 0xc00000 && !s_board.bios) {
        a &= ~1u;
        return ((uint16_t)ms_bios_read8(a) << 8) | ms_bios_read8(a + 1);
    }''')
    bus = replace_once(bus, '    memcpy(s_vec_page, prom_page(0), 0x10000);\n    memcpy(s_vec_page, s_board.bios, 0x80);',
                       '    ms_prom_attach(s_board.prom, s_board.prom_size);')
    # The vector overlay is resolved through the slow bus, so no 64 KiB copy exists.
    bus = '\n'.join(line for line in bus.splitlines() if not line.startswith('static uint8_t s_vec_page[')) + '\n'
    bus = replace_once(bus, 'static uint16_t dev_r16(uint32_t a) {', '''static uint16_t dev_r16(uint32_t a) {
    if (a >= 0xc00000 && a < 0xd00000)
        return ((uint16_t)ms_bios_read8(a) << 8) | ms_bios_read8(a + 1);
    if (a < 0x100000 || (a >= 0x200000 && a < 0x300000)) {
        if (a < 0x80 && s_bios_vectors)
            return ((uint16_t)ms_bios_read8(a) << 8) | ms_bios_read8(a + 1);
        uint32_t index = prom_index(a);
        return ms_prom_read16(index);
    }''')
    bus = replace_once(bus, 'static uint8_t dev_r8(uint32_t a) {', '''static uint8_t dev_r8(uint32_t a) {
    if (a >= 0xc00000 && a < 0xd00000) return ms_bios_read8(a);
    if (a < 0x100000 || (a >= 0x200000 && a < 0x300000)) {
        if (a < 0x80 && s_bios_vectors) return ms_bios_read8(a);
        return ms_prom_read8(prom_index(a));
    }''')
    output = ROOT / 'build/target_runtime'; output.mkdir(exist_ok=True, parents=True)
    (output / 'target_bus.c').write_text('// Generated VDAC4 paged-ROM adaptation; upstream MIT notice follows.\n' + bus, encoding='utf-8')
    lspc=(ROOT/'third_party/metalslug/neogeorecomp/src/lspc.c').read_text(encoding='utf-8')
    lspc=replace_once(lspc,'#include "ng_internal.h"','#include "ng_internal.h"\n#include "video_plan.h"')
    body = '''        lspc_vram[vram_index(s_addr)] = v;
        s_addr = (uint16_t)((s_addr & 0x8000) | ((s_addr + s_mod) & 0x7FFF));'''
    lspc=replace_once(lspc,body,'        write_data(v,0,0);')
    lspc=replace_once(lspc,'void lspc_write(uint32_t addr, uint16_t v) {','''
void ms_plan_write_sprite_word(unsigned index,uint16_t before,uint16_t after,uint32_t writer,uint32_t owner);
static inline void write_data(uint16_t value,uint32_t writer,uint32_t owner) {
    const unsigned index=vram_index(s_addr);
    if(s_addr<381*64)ms_plan_write_sprite_word(index,lspc_vram[index],value,writer,owner);
    lspc_vram[index]=value;
    s_addr=(uint16_t)((s_addr&0x8000)|((s_addr+s_mod)&0x7fff));
}
void lspc_write(uint32_t addr, uint16_t v) {''')
    lspc+='''
void ms_lspc_address_data(uint32_t pair,uint32_t writer,uint32_t owner) {
    s_addr=(uint16_t)(pair>>16);
    write_data((uint16_t)pair,writer,owner);
}
void ms_lspc_write_graphics(uint32_t addr,uint16_t value,uint32_t writer,uint32_t owner) {
    switch(addr&0xe) {
    case 0: s_addr=value;break;
    case 2: write_data(value,writer,owner);break;
    default: lspc_write(addr,value);break;
    }
}
'''
    (output/'target_lspc.c').write_text(lspc,encoding='utf-8')
    io=(ROOT/'third_party/metalslug/neogeorecomp/src/io.c').read_text(encoding='utf-8')
    start=io.index('    time_t t = time(NULL);')
    end=io.index('    return (uint64_t)bcd',start)
    # Public VDAC4 ABI has no wall-clock service. Valid reproducible calendar;
    # the RTC serial protocol and its TP clock still follow exact board cycles.
    io=io[:start]+'''    struct tm tmv = {0};
    tmv.tm_year = 126; tmv.tm_mon = 10; tmv.tm_mday = 14; tmv.tm_wday = 6;
'''+io[end:]
    (output/'target_io.c').write_text(io,encoding='utf-8')
    z80=(ROOT/'third_party/metalslug/neogeorecomp/ext/z80/z80.c').read_text(encoding='utf-8')
    z80='extern void ms_z80_fault(const char* message, unsigned value);\n'+z80
    import re
    z80,n=re.subn(r'fprintf\(stderr, ("[^"\n]*"), ([^;]+)\);',r'ms_z80_fault(\1, \2);',z80)
    if n!=4: raise RuntimeError('Review upstream Z80 diagnostics')
    # Память Z80 читается через таблицу 2 КиБ страниц, которую звуковой код
    # пересчитывает при смене банка или ПЗУ: без вызова по указателю и деления.
    fast='''extern const uint8_t* ms_z80_read_page[32];
extern uint8_t ms_z80_ram[0x800];
static inline uint8_t rb(z80* const z, uint16_t addr) {
  (void)z; return ms_z80_read_page[addr >> 11][addr & 0x7FF];
}

static inline void wb(z80* const z, uint16_t addr, uint8_t val) {
  (void)z; if (addr >= 0xF800) ms_z80_ram[addr & 0x7FF] = val;
}

static inline uint16_t rw(z80* const z, uint16_t addr) {
  return (uint16_t)((rb(z, (uint16_t)(addr + 1)) << 8) | rb(z, addr));
}

static inline void ww(z80* const z, uint16_t addr, uint16_t val) {
  wb(z, addr, val & 0xFF);
  wb(z, (uint16_t)(addr + 1), val >> 8);
}
'''
    start=z80.index('static inline uint8_t rb(z80* const z, uint16_t addr) {')
    end=z80.index('static inline void pushw(')
    z80=z80[:start]+fast+'\n'+z80[end:]
    # Флаги и признаки прерываний — байты, а не битовые поля: запись битового
    # поля на Xtensa — чтение, изменение и запись байта на каждой команде.
    header=(ROOT/'third_party/metalslug/neogeorecomp/ext/z80/z80.h').read_text(encoding='utf-8')
    header=replace_once(header,'  bool sf : 1, zf : 1, yf : 1, hf : 1, xf : 1, pf : 1, nf : 1, cf : 1;','  bool sf, zf, yf, hf, xf, pf, nf, cf;')
    header=replace_once(header,'  bool iff1 : 1, iff2 : 1;','  bool iff1, iff2;')
    header=replace_once(header,'  bool halted : 1;','  bool halted;')
    header=replace_once(header,'  bool int_pending : 1, nmi_pending : 1;','  bool int_pending, nmi_pending;')
    header=header.replace('Z80_Z80_H_','MS_TARGET_Z80_H_')
    (output/'target_z80.h').write_text(header,encoding='utf-8')
    z80=replace_once(z80,'#include "z80.h"','#include "target_z80.h"')
    (output/'target_z80.c').write_text(z80,encoding='utf-8')
    print('Target memory bus: streamed fixed/banked PROM, BIOS vector overlay, no 2 MiB resident program')


if __name__ == '__main__': main()
