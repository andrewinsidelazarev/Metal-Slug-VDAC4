"""Build the Z80 SPG with the approved artwork and live Metal Slug bar."""
from pathlib import Path
import hashlib
import base64
import json
import re
import subprocess
import zlib
from prepare_roms import ROOT
from build_loader_art import main as build_art
ASM = Path('E:/zx/z80/tsconf_project/exe/sjasmplus/sjasmplus.exe')
SPG = Path('E:/zx/z80/tsconf_project/exe/spgbld/spgbld.exe')


def main():
    build_art()
    output = ROOT / 'build/launcher'; launcher = ROOT / 'launcher'
    order=re.search(r'^#define MS_MODULE_BOOT_ORDER ([0-9,]+)$',(ROOT/'include/module_order.h').read_text(),re.M)[1]
    modules=len(order.split(','))
    if sorted(map(int,order.split(',')))!=list(range(modules)) or modules not in (4,5):raise ValueError('Invalid code module order')
    sizes=[(ROOT/f'build/esp/MSCODE{i}.ELF').stat().st_size for i in map(int,order.split(','))]
    if sizes!=sorted(sizes,reverse=True):raise ValueError('Code ELFs must load in descending stored size to reuse relocation input memory')
    found=re.search(r'^#define MS_MODULE_CACHE_NAMES (.+)$',(ROOT/'include/module_order.h').read_text(),re.M)
    names=re.findall(r'"(M[0-9][A-Z2-7]{6}\.ELF)"',found[1]) if found else []
    if len(names)!=modules:raise ValueError('include/module_order.h: MS_MODULE_CACHE_NAMES does not match the modules')
    (output/'module_order.inc').write_text(f'CodeModules equ {modules}\nCodeOrder: db '+order+'\n',encoding='ascii')
    # CodeCacheNames: 6 знаков имени модуля в кэше ESP по его номеру (имя — «M», номер, они, «.ELF»); под #B800.
    (output/'module_names.inc').write_text('CodeCacheNames:\n'+''.join(f'        db "{n[2:8]}"\n' for n in names),encoding='ascii')
    elf = output / 'msmem.elf'
    if not elf.is_file(): raise RuntimeError('Build target/prepare first')
    stamp = int(hashlib.sha256(elf.read_bytes()).hexdigest()[:8], 16)
    (output / 'prepare.inc').write_text(f'PREP_SIZE equ {elf.stat().st_size}\nPREP_STAMP equ #{stamp:08X}\n', encoding='ascii')
    # A launcher-only repair must identify the already compiled native app.
    native = (ROOT/'build/esp/mslug.app.elf').read_bytes()
    header = (ROOT/'build/target_runtime/build_id.h').read_text()
    identity = int(re.search(r'^#define MS_APP_BUILD 0x([0-9a-fA-F]{8})u$',header,re.M)[1],16)
    if identity.to_bytes(4,'little') not in native:
        raise ValueError('Native ELF does not contain the configured build ID')
    # USB freshness compares FAT timestamps by age. Name the cached main ELF
    # by its bytes, so a newer timestamp cannot select a different executable.
    stem = base64.b32encode(hashlib.sha256(native).digest()[:5]).decode('ascii')
    (output/'build_id.inc').write_text(f'MS_APP_BUILD EQU #{identity:08X}\n'
                                       f'        DEFINE MS_MAIN_CACHE_NAME "{stem}.ELF"\n',encoding='ascii')
    run = subprocess.run([str(ASM), '--nologo', '--msg=war', '--inc=fat32', '--inc=.',
        '--sym=../build/launcher/mslug.sym', '--lst=../build/launcher/mslug.lst', 'mslug.asm'],
        cwd=launcher, capture_output=True)
    (output / 'asm.log').write_bytes(run.stdout + run.stderr)
    if run.returncode: raise RuntimeError((run.stdout + run.stderr).decode(errors='replace')[-4000:])
    art = json.loads((output / 'splash.json').read_text())
    blocks = [(2, output / 'mslug_z80.bin'), (14, launcher / 'fat32/fat32.bin'),
              (15, launcher / 'fat32/fat32-work.bin'), (57, elf), (58, output / 'splash.dl')]
    blocks += [(art['first_page'] + i, output / f'splash_{i:02}.bin') for i in range(art['pages'])]
    pages = [page for page, _ in blocks]
    if len(pages) != len(set(pages)) or 0xf7 in pages: raise RuntimeError('SPG page allocation collision')
    if any(path.stat().st_size > 16384 for _, path in blocks): raise RuntimeError('SPG block exceeds a page')
    ini = ['Desc = Metal Slug VDAC4', 'Start = #8000', 'Stack = #bff0',
           'Resident = #5b00', 'Page3 = 32', 'Clock = 2', 'INT = 0', 'Pager = 0']
    ini += [f'Block = #c000, {page}, {path.relative_to(ROOT).as_posix()}' for page, path in blocks]
    (output / 'mslug.ini').write_text('\n'.join(ini) + '\n', encoding='ascii')
    subprocess.run([str(SPG), '-b', 'build/launcher/mslug.ini', 'build/launcher/_MSLUG.SPG', '-c', '0'],
                   cwd=ROOT, check=True)
    print(f'_MSLUG.SPG: {len(blocks)} pages, no mouse ports, live artwork, build {identity:08x}')


if __name__ == '__main__': main()
