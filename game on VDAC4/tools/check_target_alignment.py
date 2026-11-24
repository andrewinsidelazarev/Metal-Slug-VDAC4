"""Check alignment after the firmware ELF loader packs the writable image."""
import hashlib
import json
from pathlib import Path
import struct
from prepare_roms import ROOT


def inspect(path):
    raw=path.read_bytes()
    if raw[:6]!=b'\x7fELF\x01\x01':raise ValueError(f'Not ELF32 LE: {path}')
    offset=struct.unpack_from('<I',raw,32)[0]
    size,count,names=struct.unpack_from('<HHH',raw,46)
    headers=[struct.unpack_from('<10I',raw,offset+i*size) for i in range(count)]
    table=raw[headers[names][4]:headers[names][4]+headers[names][5]]
    sections={table[h[0]:].split(b'\0',1)[0].decode():h for h in headers}
    packed=0;result=[]
    for name in ('.data','.rodata','.data.rel.ro','.bss'):
        h=sections.get(name)
        if not h or not h[5]:continue
        required=max(4,h[8])
        if packed%required:raise ValueError(f'{path.name}: packed {name} offset 0x{packed:x} violates alignment {required}')
        result.append({'section':name,'packed_offset':packed,'bytes':h[5],'alignment':required})
        packed+=h[5]
    return {'sha256':hashlib.sha256(raw).hexdigest(),'sections':result}


def main():
    report={}
    for name in ('mslug.app.elf',*sorted(p.name for p in (ROOT/'build/esp').glob('MSCODE*.ELF'))):
        report[name]=inspect(ROOT/'build/esp'/name)
    old=ROOT/'build/regression/black-screen-32536ccf.elf'
    if old.exists():
        try:inspect(old)
        except ValueError as error:print(f'Reproduced old packing fault: {error}')
        else:raise RuntimeError('Old unaligned ELF was accepted')
    (ROOT/'build/esp/alignment-report.json').write_text(json.dumps({'passed':True,'files':report},indent=2)+'\n')
    print(f'Firmware-packed section alignment: {len(report)} ELF files passed')


if __name__=='__main__':main()
