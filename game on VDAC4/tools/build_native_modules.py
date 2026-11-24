"""Build four bounded code ELFs; avoids a two-copy 9 MiB monolithic load peak."""
import concurrent.futures
import hashlib
from pathlib import Path
import subprocess
from prepare_roms import ROOT
from native_modules import main as prepare

BIN=Path('E:/zx/esp/.espressif/tools/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin')


def main():
    prepare();folder=ROOT/'build/modules';out=ROOT/'build/esp';out.mkdir(exist_ok=True,parents=True)
    flags=['-Os','-fPIC','-mlongcalls','-fvisibility=hidden','-fdata-sections','-ffunction-sections',
           '-fstrict-aliasing','-fwrapv','-DNG_TARGET','-DNDEBUG','-Dmain=app_main',
           '-Wno-unused-label','-Wno-unused-variable','-I'+str(folder/'include'),
           '-I'+str(ROOT/'include'),'-I'+str(ROOT/'third_party/metalslug/neogeorecomp/include')]
    common=b''.join(p.read_bytes() for p in sorted((folder/'include').rglob('*.h')))+(folder/'recomp_common.h').read_bytes()+(ROOT/'include/native_module.h').read_bytes()
    sources=[folder/f'recomp_{i:02}.c' for i in range(16)]+[folder/f'entry{i}.c' for i in range(4)]
    def compile_one(source):
        target=source.with_suffix('.o');stamp=source.with_suffix('.sha256')
        digest=hashlib.sha256(source.read_bytes()+common+str(flags).encode()).hexdigest()
        if not target.exists() or not stamp.exists() or stamp.read_text()!=digest:
            result=subprocess.run([str(BIN/'xtensa-esp32s3-elf-gcc.exe'),*flags,'-c',str(source),'-o',str(target)],capture_output=True,text=True)
            if result.returncode:raise RuntimeError(result.stderr)
            stamp.write_text(digest)
        print(source.name,flush=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:list(pool.map(compile_one,sources))
    for group in range(4):
        output=out/f'MSCODE{group}.ELF'
        objects=[folder/f'recomp_{i:02}.o' for i in range(group*4,group*4+4)]+[folder/f'entry{group}.o']
        subprocess.run([str(BIN/'xtensa-esp32s3-elf-gcc.exe'),'-nostdlib','-nostartfiles','-shared','-e','app_main','-Wl,--gc-sections','-Wl,--strip-all',*[str(p) for p in objects],'-o',str(output)],check=True)
        subprocess.run([str(BIN/'xtensa-esp32s3-elf-strip.exe'),'--strip-unneeded','--remove-section=.comment','--remove-section=.got.loc','--remove-section=.dynamic','--remove-section=.xt.lit','--remove-section=.xt.prop','--remove-section=.xtensa.info',str(output)],check=True)
        subprocess.run(['C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe','E:/zx/R-Type VDAC4/Source/Tools/vdac4_check_symbols.py',str(output)],check=True)
        print(f'{output.name}: {output.stat().st_size} bytes',flush=True)


if __name__=='__main__':main()
