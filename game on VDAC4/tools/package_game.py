"""Assemble the local SD-card directory and record conservative memory estimates."""
import hashlib
import json
import re
import shutil
import subprocess
from prepare_roms import ROOT
from check_evo_cache import implementation as evo_implementation
from compare_modules import implementation as logic_implementation
from verify_late_pages import implementation as late_implementation

READELF='E:/zx/esp/.espressif/tools/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin/xtensa-esp32s3-elf-readelf.exe'


def loaded_bytes(path):
    text=subprocess.run([READELF,'-SW',str(path)],capture_output=True,text=True,check=True).stdout
    total=0
    for line in text.splitlines():
        row=re.match(r'\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)',line)
        if row and row[1] in ('.text','.rodata','.data','.data.rel.ro','.bss','.got','.got.plt'):
            total+=(int(row[2],16)+15)&~15
    if not total:raise RuntimeError(f'No loadable sections: {path}')
    return total


def main():
    folder=ROOT/'dist/GAMES/VDAC4/Metal Slug';folder.mkdir(parents=True,exist_ok=True)
    sources={'_MSLUG.SPG':ROOT/'build/launcher/_MSLUG.SPG','MSLUG.ELF':ROOT/'build/esp/mslug.app.elf','MSLUG.DAT':ROOT/'build/assets/MSLUG.DAT'}
    sources.update({f'MSCODE{i}.ELF':ROOT/f'build/esp/MSCODE{i}.ELF' for i in range(4)})
    report={}
    for name,source in sources.items():
        if not source.is_file():raise RuntimeError(f'Build {source} first')
        shutil.copy2(source,folder/name)
        report[name]={'bytes':source.stat().st_size,'sha256':hashlib.sha256(source.read_bytes()).hexdigest()}
        if source.suffix.lower()=='.elf':report[name]['loaded_section_bytes']=loaded_bytes(source)
    identity=re.search(r'MS_APP_BUILD (0x[0-9a-f]+)',(ROOT/'build/target_runtime/build_id.h').read_text())[1]
    asm_identity=re.search(r'MS_APP_BUILD EQU #([0-9A-F]+)',(ROOT/'build/launcher/build_id.inc').read_text())[1]
    if int(identity,16)!=int(asm_identity,16):raise RuntimeError('Loader/app build identity differs')
    resident=report['MSLUG.ELF']['loaded_section_bytes'];peak=resident+report['MSLUG.ELF']['bytes']
    order=list(map(int,re.search(r'^#define MS_MODULE_BOOT_ORDER ([0-9,]+)$',(ROOT/'include/module_order.h').read_text(),re.M)[1].split(',')))
    if sorted(order)!=[0,1,2,3]:raise RuntimeError('Invalid code module boot order')
    sizes=[report[f'MSCODE{i}.ELF']['bytes'] for i in order]
    if sizes!=sorted(sizes,reverse=True):raise RuntimeError('Code modules need descending stored size during boot')
    for i in order:
        code=report[f'MSCODE{i}.ELF'];resident+=code['loaded_section_bytes'];peak=max(peak,resident+code['bytes'])
    smoke=json.loads((ROOT/'build/integration/report.json').read_text())
    evo=json.loads((ROOT/'build/launcher/evo-cache-report.json').read_text())
    logic=json.loads((ROOT/'build/validation/native-paged/modules-report.json').read_text())
    if not evo['passed'] or evo['implementation_sha256']!=evo_implementation() or evo['launcher_binary_sha256']!=hashlib.sha256((ROOT/'build/launcher/mslug_z80.bin').read_bytes()).hexdigest():
        raise RuntimeError('Current assembled Evo cache/prefetch and protected WC paths need verification')
    if not logic['passed'] or logic['implementation_sha256']!=logic_implementation():raise RuntimeError('Current PROM word reads and page dispatcher need the complete ROM-state trace comparison')
    if not smoke['passed'] or not smoke.get('sequential_flash_boot') or not smoke.get('internal_stack_budget_passed') or not smoke.get('cancelled_pending_io_rejected'):
        raise RuntimeError('Run verify_integration.py with flash-cache and internal-stack regressions first')
    xtensa=json.loads((ROOT/'build/qemu/report.json').read_text())
    coverage=json.loads((ROOT/'build/native-coverage.json').read_text())
    if not coverage['passed'] or any(coverage['code_elf_sha256'].get(f'MSCODE{i}.ELF')!=report[f'MSCODE{i}.ELF']['sha256'] for i in range(4)):
        raise RuntimeError('Current code modules need attract 092252 regression and gameplay coverage')
    if not any(r['case']=='autoplay' and r['frames']==120000 and r['passed'] and r.get('trace_sha256')==r.get('reference_sha256') for r in coverage['cases']):
        raise RuntimeError('Current modules need the 120000-frame restart/continue ROM-state regression')
    late=json.loads((ROOT/'build/late-pages-report.json').read_text())
    autoplay=next(r for r in coverage['cases'] if r['case']=='autoplay')
    if not late['passed'] or late['implementation_sha256']!=late_implementation() or late['input_sha256']!=autoplay['input_sha256']:
        raise RuntimeError('Newly profiled ROM pages need independent Musashi register/CCR/PC/bus replay')
    if xtensa.get('firmware_reserve_bytes',0)<1536*1024:
        raise RuntimeError('Xtensa test must reserve the modeled firmware PSRAM')
    if xtensa.get('code_module_order')!=order:raise RuntimeError('Current module boot order not exercised by Xtensa QEMU')
    regression=ROOT/'build/regression/code3-555f290e/mslug.app.elf'
    if regression.exists():
        previous=json.loads((ROOT/'build/qemu/regression-report.json').read_text())
        if not previous['passed'] or previous['elf_sha256'].get('mslug.app.elf')!=hashlib.sha256(regression.read_bytes()).hexdigest():
            raise RuntimeError('Saved CODE3 allocation failure needs its fragmentation regression')
    alignment=json.loads((ROOT/'build/esp/alignment-report.json').read_text())
    # Рендер исходной графики: попиксельная сверка контрольных кадров через модель FT812.
    native=json.loads((ROOT/'build/gpu-native/report.json').read_text())
    if not native['passed'] or len(native['frames'])<8:raise RuntimeError('Run tools/verify_native_gpu.py for the native renderer first')
    audio=json.loads((ROOT/'build/audio/check-report.json').read_text())
    bank=json.loads((ROOT/'build/assets/MSAUDIO.json').read_text())
    shadow=json.loads((ROOT/'build/audio/shadow-report.json').read_text())
    mix=json.loads((ROOT/'build/audio/mix-report.json').read_text())
    if not mix['passed'] or mix['audio_sha256']!=bank['sha256']:
        raise RuntimeError('Current audio mix and group controls need verification')
    target_audio=json.loads((ROOT/'build/esp/audio-report.json').read_text())
    if not target_audio['passed'] or target_audio['elf_sha256']!=report['MSLUG.ELF']['sha256']:
        raise RuntimeError('Current target synthesis exclusion was not checked')
    implementation=hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in ('src/audio_bank.cpp','include/audio_bank.h','third_party/foxen_flac/foxen-flac.c','third_party/foxen_flac/foxen-flac.h'))).hexdigest()
    if not audio['passed'] or audio['audio_sha256']!=bank['sha256'] or audio['implementation_sha256']!=implementation or not shadow['passed']:
        raise RuntimeError('Current audio bank, decoder and ROM sound protocol checks required')
    if xtensa.get('dat_sha256')!=report['MSLUG.DAT']['sha256']:
        raise RuntimeError('Current HQ DAT was not exercised by Xtensa QEMU')
    for name in ('MSLUG.ELF',*(f'MSCODE{i}.ELF' for i in range(4))):
        source_name='mslug.app.elf' if name=='MSLUG.ELF' else name
        sha=report[name]['sha256']
        if not xtensa['passed'] or xtensa['elf_sha256'].get(source_name)!=sha:
            raise RuntimeError(f'Current {name} was not passed by Xtensa QEMU')
        if not alignment['passed'] or alignment['files'][source_name]['sha256']!=sha:
            raise RuntimeError(f'Current {name} packed section alignment not verified')
    dynamic=max(row['tracked_peak_bytes'] for row in smoke['runs'])
    # Резерв прошивки во время игры по журналу платы 5B105952: минимум свободной PSRAM 1013792 байта
    # при 4785200 байт секций кода и 1873860 байт данных игры — прошивке хватало ~0.72 МиБ. Берём 1 МиБ.
    runtime_reserve=1024*1024
    budget={'loaded_sections':resident,'runtime_allocations_upper_bound':dynamic,'load_peak':peak,
            'runtime_peak':resident+dynamic,'firmware_reserve_assumed':1536*1024,'runtime_firmware_reserve':runtime_reserve,'psram_bytes':8*1024*1024,
            'scope':'section/allocator model; fragmentation and actual firmware free PSRAM require hardware measurement'}
    def footprint(bytes):return ((bytes+4095)//4096)*4096+4096
    flash_peak=8192+footprint(report['MSLUG.ELF']['bytes'])+max(footprint(report[f'MSCODE{i}.ELF']['bytes']) for i in range(4))
    budget.update(flash_cache_bytes_assumed=1536*1024,flash_peak=flash_peak)
    if flash_peak>1536*1024:raise RuntimeError(f'Active app plus one code module exceeds flash cache: {flash_peak}')
    if peak+1536*1024>8*1024*1024 or resident+dynamic+runtime_reserve>8*1024*1024:raise RuntimeError(f'PSRAM budget exceeded: {budget}')
    manifest={'build_id':identity,'files':report,'memory_estimate':budget,'hardware_tested':False,
              'code_module_order':order,
              'boot_protocol':'main app first, then descending-size upload/relocate one code ELF at a time via CMD78/F8; GPU/audio workspaces allocated afterward'}
    (folder/'BUILD.json').write_text(json.dumps(manifest,indent=2)+'\n')
    shutil.copy2(ROOT/'docs/INSTALL.txt',folder/'README.txt')
    shutil.copy2(ROOT/'THIRD_PARTY.md',folder/'THIRD_PARTY.md')
    licenses=folder/'licenses';licenses.mkdir(exist_ok=True)
    for source,name in [('LICENSE','Port-MIT.txt'),('licenses/GPL-2.0.txt','Launcher-GPL-2.0.txt'),
        ('launcher/fat32/LICENSE','FAT32-MIT.txt'),('third_party/metalslug/LICENSE','metalslug-MIT.txt'),
        ('third_party/metalslug/neogeorecomp/LICENSE','neogeorecomp-MIT.txt'),
        ('third_party/metalslug/neogeorecomp/ext/z80/LICENSE','z80-MIT.txt'),
        ('third_party/metalslug/neogeorecomp/ext/ymfm/LICENSE','ymfm-BSD-3.txt')]:
        shutil.copy2(ROOT/source,licenses/name)
    shutil.copy2(ROOT/'third_party/vdac4_sdk/LICENSE',licenses/'VDAC4-SDK-MIT.txt')
    shutil.copy2(ROOT/'third_party/foxen_flac/LICENSE',licenses/'foxen-flac-LGPL-2.1.txt')
    (folder/'MSLUG.SPG').unlink(missing_ok=True) # Renamed loader; keep a single launch entry.
    print(json.dumps({'folder':str(folder),'build_id':identity,'memory_estimate':budget},indent=2))


if __name__=='__main__':main()
