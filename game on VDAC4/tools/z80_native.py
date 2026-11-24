"""Статический перевод звукового драйвера M1 (код Z80 0000..7FFF) в C.

Каждая инструкция становится меткой L_xxxx с телом из того же интерпретатора
target_z80.c (такты, inc_r, флаги — его вспомогательные функции), но без
выборки и декодирования опкода: что исполнять, известно при сборке. Известные
переходы — прямой goto; RET, JP (HL), JP (IX) — через switch по адресу.
Адрес вне перевода исполняется одним шагом интерпретатора (как и BIOS SM1).

Выход в цикл звука (z80_run_to): когда такты дошли до срока (таймер YM или
цель), после портов, EI/DI/HALT и всех ED-инструкций (RETI/RETN, ввод-вывод),
и при переходе на холостой цикл 1E5B. Обработка прерываний — process_interrupts
после выхода, как после каждого шага интерпретатора (внутри перевода она
ничего не делала бы: ничего не ожидает и ничего не разрешено).

Входные данные: ПЗУ M1 и покрытие адресов инструкций за игру
(build/audio/z80-coverage.bin), плюс статический обход переходов от них.
"""
import re
from pathlib import Path
from prepare_roms import ROOT

RUNTIME=ROOT/'build/target_runtime'
HOOKS=(0x4fa3,0x5084,0x4c84,0x504e,0x5210)   # точки, где прошивка ловит действия драйвера
IDLE=0x1e5b


def cycles(source,name):
    m=re.search(r'static const uint8_t '+name+r'\[256\] = \{([^}]*)\}',source,re.S)
    return [int(v) for v in re.findall(r'\d+',m[1])]


def case_bodies(source,function):
    """Тела case 0xNN: switch(opcode) функции exec_opcode — до break на уровне 0."""
    start=source.index('void '+function+'(z80* const z, uint8_t opcode) {')
    sw=source.index('switch (opcode) {',start)+len('switch (opcode) {')
    bodies={};i=sw
    case=re.compile(r'\s*case (0x[0-9A-Fa-f]{2}):')
    while True:
        m=case.match(source,i)
        if not m:
            if re.match(r'\s*default:',source[i:]):break
            raise ValueError('parse '+source[i:i+80])
        labels=[int(m[1],16)];i=m.end()
        while (m:=case.match(source,i)):labels.append(int(m[1],16));i=m.end()
        depth=0;j=i
        while True:
            c=source[j]
            if c=='{':depth+=1
            elif c=='}':depth-=1
            if depth==0 and source.startswith('break;',j):break
            j+=1
        body=source[i:j].strip()
        for label in labels:bodies[label]=body
        i=j+len('break;')
        k=source.index('\n',i);i=k   # пропускаем комментарий строки
    return bodies


LEN2={0x06,0x0E,0x16,0x1E,0x26,0x2E,0x36,0x3E,0x10,0x18,0x20,0x28,0x30,0x38,
      0xC6,0xCE,0xD6,0xDE,0xE6,0xEE,0xF6,0xFE,0xD3,0xDB,0xCB}
LEN3={0x01,0x11,0x21,0x31,0x22,0x2A,0x32,0x3A,0xC2,0xC3,0xCA,0xD2,0xDA,0xE2,0xEA,0xF2,0xFA,
      0xC4,0xCC,0xCD,0xD4,0xDC,0xE4,0xEC,0xF4,0xFC}
DISP={0x34,0x35,0x36,0x46,0x4E,0x56,0x5E,0x66,0x6E,0x7E,0x70,0x71,0x72,0x73,0x74,0x75,0x77,
      0x86,0x8E,0x96,0x9E,0xA6,0xAE,0xB6,0xBE}


def base_len(op):return 3 if op in LEN3 else 2 if op in LEN2 else 1


def length(rom,pc):
    op=rom[pc]
    if op==0xED:return 4 if rom[pc+1] in (0x43,0x4B,0x53,0x5B,0x63,0x6B,0x73,0x7B) else 2
    if op in (0xDD,0xFD):
        n=rom[pc+1]
        if n==0xCB:return 4
        if n in (0xDD,0xFD,0xED):return 1      # повторный префикс: как одиночный опкод
        return 1+base_len(n)+(1 if n in DISP else 0)
    return base_len(op)


def flow(rom,pc):
    """(следующий адрес или None, статические цели перехода)."""
    op=rom[pc];n=pc+length(rom,pc);w=rom[pc+1]|rom[pc+2]<<8 if pc+2<len(rom) else 0
    s8=lambda b:b-256 if b>127 else b
    if op==0xC3:return None,[w]
    if op in (0xC2,0xCA,0xD2,0xDA,0xE2,0xEA,0xF2,0xFA):return n,[w]
    if op in (0xCD,0xC4,0xCC,0xD4,0xDC,0xE4,0xEC,0xF4,0xFC):return n,[w]
    if op==0x18:return None,[(n+s8(rom[pc+1]))&0xffff]
    if op in (0x10,0x20,0x28,0x30,0x38):return n,[(n+s8(rom[pc+1]))&0xffff]
    if op in (0xC7,0xCF,0xD7,0xDF,0xE7,0xEF,0xF7,0xFF):return n,[op&0x38]
    if op in (0xC9,0xE9):return None,[]
    if op in (0xDD,0xFD) and rom[pc+1]==0xE9:return None,[]
    if op==0xED and rom[pc+1] in (0x45,0x4D,0x55,0x5D,0x65,0x6D,0x75,0x7D):return None,[]   # RETN/RETI
    return n,[]


def main():
    source=(RUNTIME/'target_z80.c').read_text(encoding='utf-8')
    cyc=cycles(source,'cyc_00');bodies=case_bodies(source,'exec_opcode')
    rom=(ROOT/'build/roms/201-m1.m1').read_bytes()
    raw=(ROOT/'build/audio/z80-coverage.bin').read_bytes()
    import struct
    counts=struct.unpack(f'<{len(raw)//4}I',raw)
    seeds=[pc for pc in range(0x8000) if counts[pc]]+[0x0000,0x0038,0x0066]
    known=set();work=list(seeds)
    while work:
        pc=work.pop()
        if pc>=0x8000-4 or pc in known:continue
        known.add(pc);nxt,targets=flow(rom,pc)
        if nxt is not None:work.append(nxt)
        work+=targets
    labels=sorted(known)
    out=[]
    out.append('/* Сгенерировано tools/z80_native.py: звуковой драйвер M1, переведённый в C. Не править. */\n')
    out.append('#include "target_z80.c"\n\n')
    out.append('/* Исполнить с z->pc до срока lim (такты z->cyc) или до события; хотя бы одну инструкцию. */\n')
    out.append('void z80n_run(z80* const z, unsigned long lim, void (*hook)(void)) {\n')
    out.append('  if (z->halted) { z80_step(z); return; }\n  goto dispatch;\n')
    exit_ops={0xFB,0xF3,0x76,0xDB,0xD3,0xED}
    def epi(target):
        if target==IDLE:return '{ process_interrupts(z); return; }'
        if target in known:return f'{{ if ((long)(z->cyc - lim) >= 0) {{ process_interrupts(z); return; }} goto L_{target:04X}; }}'
        return '{ if ((long)(z->cyc - lim) >= 0) { process_interrupts(z); return; } goto dispatch; }'
    for pc in labels:
        op=rom[pc];size=length(rom,pc);nxt,targets=flow(rom,pc)
        body=bodies.get(op)
        if body is None:raise ValueError(f'no body for {op:02X} at {pc:04X}')
        text=' '.join(f'{b:02X}' for b in rom[pc:pc+size])
        out.append(f'L_{pc:04X}: /* {text} */\n')
        if pc in HOOKS:out.append('  hook();\n')
        out.append(f'  {{ const uint8_t opcode = 0x{op:02X}; (void)opcode; z->pc = 0x{(pc+1)&0xffff:04X}; z->cyc += {cyc[op]}; inc_r(z);\n    {body}\n  }}\n')
        follow=(pc+size)&0xffff
        if op in exit_ops or (op in (0xDD,0xFD) and rom[pc+1] in (0xDD,0xFD,0xED)):
            out.append('  process_interrupts(z); return;\n');continue
        for t in targets:
            out.append(f'  if (z->pc == 0x{t:04X}) {epi(t)}\n')
        if nxt is None:
            out.append('  { if ((long)(z->cyc - lim) >= 0) { process_interrupts(z); return; } goto dispatch; }\n')
        else:
            out.append(f'  if (z->pc != 0x{follow:04X}) {{ if ((long)(z->cyc - lim) >= 0) {{ process_interrupts(z); return; }} goto dispatch; }}\n')
            out.append(f'  {epi(follow)}\n')
    out.append('dispatch:\n  switch (z->pc) {\n')
    for pc in labels:out.append(f'  case 0x{pc:04X}: goto L_{pc:04X};\n')
    out.append('  default: z80_step(z); return;   /* вне перевода: один шаг интерпретатора */\n  }\n}\n')
    (RUNTIME/'z80_native.c').write_text(''.join(out),encoding='utf-8')
    print(f'z80_native.c: {len(labels)} instructions ({len([p for p in seeds if p<0x8000])} covered)')


if __name__=='__main__':main()
