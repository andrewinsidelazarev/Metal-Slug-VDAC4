"""Package the native C++ port only after checks of the current ELF/DAT files."""
import hashlib,json,re,shutil
from prepare_roms import ROOT
from check_cpp_audio_frames import implementation as cpp_implementation
from check_evo_cache import implementation as cache_implementation
from check_native_asset_pressure import implementation as pressure_implementation
from check_io_optimization import implementation as io_implementation

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def report(p):return json.loads((ROOT/p).read_text(encoding='utf-8'))
def require(ok,reason):
    if not ok:raise ValueError(reason)

def main():
    tests=ROOT/'build/optimization-20261116';target=ROOT/'build/esp'
    files={'_MSLUG.SPG':ROOT/'build/launcher/_MSLUG.SPG','MSLUG.ELF':target/'mslug.app.elf','MSLUG.DAT':ROOT/'build/assets/MSLUG.DAT'}
    files.update({f'MSCODE{i}.ELF':target/f'MSCODE{i}.ELF' for i in range(4)})
    rows={name:{'bytes':path.stat().st_size,'sha256':sha(path)} for name,path in files.items()}
    identity=re.search(r'MS_APP_BUILD 0x([a-f0-9]+)u',(ROOT/'build/target_runtime/build_id.h').read_text())[1]
    require(f'#{identity.upper()}' in (ROOT/'build/launcher/build_id.inc').read_text(),'Loader/app build identity differs')
    q=report('build/qemu/report.json');require(q['passed'] and q['first_frame_rendered'],'Current Xtensa boot/frame check required')
    fixture=sha(ROOT/'tests/qemu/main/main.c')
    require(q.get('Evo_SPI_gate_modeled') and q.get('Evo_DMA_readback_verified') and q.get('fixture_sha256')==fixture,'Evo SPI gate and DMA readback check required')
    blocked=report('build/qemu/spi-blocked-report.json')
    require(blocked['passed'] and blocked.get('fixture_sha256')==fixture and blocked['elf_sha256']==q['elf_sha256'],'Current ignored-SPI startup rejection required')
    stack_regression=report('build/qemu/stack-regression-report.json')
    require(stack_regression['passed'] and stack_regression.get('fixture_sha256')==fixture and stack_regression.get('fragmented_internal_heap'),'Physical-launch stack failure must be reproduced first')
    require(q.get('fragmented_internal_heap') and q.get('logic_frames',0)>=12000,'Current Xtensa run with fragmented internal memory required')
    logic_stack=next((s for s in q.get('task_stacks',[]) if s['id']==2),{})
    require(logic_stack.get('bytes')==16384 and logic_stack.get('free',0)>=4096,'Measured logic stack headroom required')
    require(q.get('io_delay_per_kib_ms',0)>=2 and q.get('pcm_stress',{}).get('prefill_frames',0)>=2048,'Bounded I/O/PCM stress required')
    bounded=report('build/io-optimization-20261116/unit-report.json')
    require(bounded['passed'] and bounded['implementation_sha256']==io_implementation(),'Current I/O and RAM_G allocator checks required')
    capture=report('build/io-optimization-20261116/frames/capture.json')
    pixels_now=report('build/io-optimization-20261116/frames/pixel-report.json')
    require(capture['passed'] and capture['implementation_sha256']==io_implementation() and pixels_now['passed'] and len(pixels_now['cases'])>=6,'Current optimized GPU pixel comparison required')
    pressure=report('build/gpu-dma-fix-20261116/asset-pressure.json')
    require(pressure['passed'] and pressure['implementation_sha256']==pressure_implementation(),'Current native asset pressure regression required')
    require(q['dat_sha256']==rows['MSLUG.DAT']['sha256'],'Xtensa used another DAT')
    alignment=report('build/esp/alignment-report.json')
    for name in ('MSLUG.ELF',*(f'MSCODE{i}.ELF' for i in range(4))):
        key='mslug.app.elf' if name=='MSLUG.ELF' else name
        require(q['elf_sha256'][key]==rows[name]['sha256'],f'Xtensa used another {name}')
        require(alignment['passed'] and alignment['files'][key]['sha256']==rows[name]['sha256'],f'Unverified ELF alignment: {name}')
    audio=report('build/esp/audio-report.json');require(audio['passed'] and audio['elf_sha256']==rows['MSLUG.ELF']['sha256'],'Native target sound exclusion required')
    protocol=report('build/optimization-20261116/native-sound-commands.json')
    sound_sha=hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in ('src/native_sound.cpp','include/native_sound.h','include/native_sound_controls.h','tests/native_sound_probe.cpp'))).hexdigest()
    require(protocol['passed'] and protocol['implementation_sha256']==sound_sha,'Current native sound protocol proof required')
    bank=report('build/assets/MSAUDIO.json');decoded=report('build/audio/check-report.json');mix=report('build/audio/mix-report.json')
    require(bank['complete'] and decoded['passed'] and mix['passed'] and decoded['audio_sha256']==bank['sha256'] and mix['audio_sha256']==bank['sha256'],'Complete offline audio decode/mix proof required')
    cpp=report('build/optimization-20261116/cpp-audio-frames.json')
    require(cpp['passed'] and cpp['implementation_sha256']==cpp_implementation(),'Current C++ gameplay/continue and sound replacement proof required')
    z80=report('build/launcher/evo-cache-report.json');binary=sha(ROOT/'build/launcher/mslug_z80.bin')
    require(z80['passed'] and z80['implementation_sha256']==cache_implementation() and z80['launcher_binary_sha256']==binary,'Current Evo cache/WC-page test required')
    dma=report('build/launcher/evo-graphics-report.json');require(dma['passed'] and dma['wc_F7_unchanged'] and dma['launcher_sha256']==binary,'Current assembled Evo DMA test required')
    pixels=report('build/optimization-20261116/clipped-frames/pixel-report.json')
    require(pixels['passed'] and len(pixels['cases'])>=6,'Primary FT pixel comparison required')
    require(min(q['task_stack_free_bytes'])>=512,'Insufficient task stack headroom')
    out=ROOT/'dist/GAMES/VDAC4/Metal Slug';out.mkdir(parents=True,exist_ok=True)
    for name,path in files.items():shutil.copy2(path,out/name)
    manifest={'build_id':'0x'+identity,'files':rows,'code':'native C++; no 68k interpreter, Z80 driver, YM or live ADPCM synthesis',
              'hardware_tested':False,'validation':{'cpp_frames':139000,'sound_command_cases':len(protocol['cases']),'primary_FT_frames':len(pixels['cases']),
              'Xtensa_QEMU':True,'WC_F7_protected':True,'audio_core':0,'render_core':1},
              'performance_scope':'SLOT1 RTL GPU timing and actual Xtensa functional journal available; new build has not been timed on Evo'}
    (out/'BUILD.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
    (out/'README.txt').write_text('Metal Slug VDAC4 native C++ build '+identity.upper()+'\n\nInstall all seven binaries/data files together. Start _MSLUG.SPG.\nDAT v5 contains aligned GPU forms and complete offline music/effects.\nWC page F7 is preserved. Audio: CPU0. Rendering: CPU1 and SLOT1.\n\nValidation and timing limits are recorded in BUILD.json.\n',encoding='utf-8')
    print(json.dumps({'build_id':manifest['build_id'],'folder':str(out),'files':len(rows),'bytes':sum(r['bytes'] for r in rows.values())},indent=2))
if __name__=='__main__':main()
