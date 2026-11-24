"""One-time adaptation of the local R-Type loader; run only on a fresh copy."""
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]


def main():
    source = ROOT / 'launcher'
    for path in source.glob('*.asm'):
        data = path.read_text(encoding='utf-8-sig')
        data = data.replace('"build/', '"../build/launcher/')
        data = data.replace('RTYPE', 'MSLUG').replace('rtype', 'mslug')
        data = data.replace('R-Type VDAC4', 'Metal Slug VDAC4').replace('R-TYPE VDAC4', 'METAL SLUG VDAC4')
        data = data.replace('RTMEM', 'MSMEM').replace('RType', 'MetalSlug').replace('RT_APP_BUILD', 'MS_APP_BUILD')
        data = data.replace('bench/README.md', '../THIRD_PARTY.md')
        path.write_text(data, encoding='utf-8')
    main = source / 'rtype.asm'
    main.rename(source / 'mslug.asm')
    path = source / 'mslug.asm'
    data = path.read_text(encoding='utf-8')
    # New protocol is [Kempston joystick, PS/2 bytes]; no mouse port accesses.
    first = data.index('        ld bc,#FADF')
    begin = data.rfind('        inc hl', 0, first)
    end = data.index('        call Ps2Open', first)
    data = data[:begin] + '        inc hl\n' + data[end:]
    data = data.replace('        and #BF', '        and #7F')
    data = data.replace('        cp 4\n        jr nz,.changed', '        cp 1\n        jr nz,.changed')
    data = data.replace('        ld b,4\n.compare:', '        ld b,1\n.compare:')
    data = data.replace('        ld bc,4\n        ldir\n        pop bc', '        ld bc,1\n        ldir\n        pop bc')
    data = data.replace('KeyLast: ds 4', 'KeyLast: ds 1').replace('KeyBuf: ds 4+PS2_DRAIN', 'KeyBuf: ds 1+PS2_DRAIN')
    # M is bit 2 of the SPACE/SYMBOL/M/N/B row; preserve its joystick bit 6.
    data = data.replace('.enter: ld b,#BF', '.enter: bit 2,a\n        jr nz,.enter_key\n        set 6,e\n.enter_key: ld b,#BF')
    path.write_text(data, encoding='utf-8')
    # Own application identity is MSLG, not RTYP. Keep the 9-byte probe layout.
    path = source / 'prepare.asm'
    data = path.read_text(encoding='utf-8').replace('#5452', '#534D').replace('#5059', '#474C')
    path.write_text(data, encoding='utf-8')
    path = source / 'display.asm'
    data = path.read_text(encoding='utf-8')
    begin = data.index('        ld a,6\n        ld de,#C000\n        ld hl,LetterFont')
    end = data.index('        ld a,1\n        ld (FtOk),a', begin)
    data = data[:begin] + data[end:]
    path.write_text(data, encoding='utf-8')


if __name__ == '__main__': main()
