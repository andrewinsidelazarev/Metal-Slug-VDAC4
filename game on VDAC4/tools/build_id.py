"""One content identity shared by the ESP application and its Z80 loader."""
import hashlib
from prepare_roms import ROOT


def main():
    paths=[]
    for folder in ('src','include','launcher','target/esp','tools','cpp'):
        base=ROOT/folder
        if base.exists():
            paths.extend(p for p in base.rglob('*') if p.is_file() and p.suffix in ('.c','.cpp','.h','.asm','.py','.ps1','.txt','.ld'))
    paths.extend(p for p in (ROOT/'assets/loader').glob('*.png'))
    paths.extend(ROOT/'assets/graphics'/name for name in ('scene-bank-layout.json','transition-banks.json','hq-palette-banks.json')
                 if (ROOT/'assets/graphics'/name).is_file())
    if (ROOT/'assets/entry-prom-lines.json').exists():paths.append(ROOT/'assets/entry-prom-lines.json')
    for name in ('cpp-hot-functions.txt','cpp-iram-functions.txt'):
        if (ROOT/'assets'/name).exists():paths.append(ROOT/'assets'/name)
    paths.extend((ROOT/'build/rom_manifest.json',ROOT/'sources.lock.json',ROOT/'tools/opus_audio.cmake'))
    if (ROOT/'build/entries.txt').exists():paths.append(ROOT/'build/entries.txt')
    paths.extend(p for p in (ROOT/'build/lift/mslug_code.py',ROOT/'build/lift/unwind.txt',ROOT/'build/assets/MSNGPU.json') if p.exists())
    paths.append(ROOT/'third_party/vdac4_sdk/zm_level.h')
    paths.extend((ROOT/'third_party/em_inflate').glob('em_inflate.*'))
    paths.extend((ROOT/'third_party/foxen_flac').glob('foxen-flac.*'))
    paths.extend(p for p in (ROOT/'build/assets/MSLUGHQ.json',ROOT/'build/assets/MSAUDIO.json',ROOT/'build/assets/MSLUG.json') if p.exists())
    digest=hashlib.sha256()
    for path in sorted(set(paths)):
        if '__pycache__' in path.parts: continue
        digest.update(path.relative_to(ROOT).as_posix().encode('utf-8'));digest.update(b'\0');digest.update(path.read_bytes())
    identity=int.from_bytes(digest.digest()[:4],'little')
    folder=ROOT/'build/target_runtime';folder.mkdir(exist_ok=True,parents=True)
    header=f'#pragma once\n#define MS_APP_BUILD 0x{identity:08x}u\n'
    if not (folder/'build_id.h').exists() or (folder/'build_id.h').read_text()!=header:
        (folder/'build_id.h').write_text(header,encoding='ascii')
    output=ROOT/'build/launcher';output.mkdir(exist_ok=True,parents=True)
    (output/'build_id.inc').write_text(f'MS_APP_BUILD EQU #{identity:08X}\n',encoding='ascii')
    return identity


if __name__=='__main__':print(f'Build {main():08X}')
