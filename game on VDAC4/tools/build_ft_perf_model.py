"""Локальная оболочка того же неизменённого RTL SLOT1, что использован R-Type."""
import hashlib,json,subprocess
from pathlib import Path
from prepare_roms import ROOT

def main():
    reference=ROOT.parent/'R-Type VDAC4/Source/Tests/rtl/vsys_main.cpp'
    model=ROOT.parent/'Tang Nano 20k VDAC/fpga/vdac2/sim/vsys/c145/obj'
    include=ROOT.parent/'tools/rtl/ucrt64/share/verilator/include'
    out=ROOT/'build/ft-perf/model';out.mkdir(parents=True,exist_ok=True)
    source=reference.read_text(encoding='utf-8')
    old='            spi.write8(REG_DLSWAP, 2);'
    if source.count(old)!=1:raise RuntimeError('Review reference host swap hook')
    source=source.replace(old,'            spi.write8(REG_DLSWAP, std::getenv("MS_TEST_SWAP") ? unsigned(std::atoi(std::getenv("MS_TEST_SWAP"))) : 2);')
    wrapper=out/'vsys_main.cpp';wrapper.write_text(source,encoding='utf-8')
    files=[*sorted(model.glob('*.cpp')),include/'verilated.cpp',include/'verilated_threads.cpp',wrapper]
    args=['-O2','-std=c++20','-w','-D_CRT_SECURE_NO_WARNINGS','-DVSYS_768',f'-I{model}',f'-I{include}',f'-I{include}/vltstd',*map(str,files),'-o',str(out/'ft_slot1.exe')]
    subprocess.run([str(ROOT.parent/'llvm/bin/clang++.exe'),*args],check=True)
    report={'model':'unchanged c145 SLOT1, 1024x768, raster 60.75 MHz, SDRAM 121.5 MHz',
            'source_harness':str(reference),'source_sha256':hashlib.sha256(reference.read_bytes()).hexdigest(),
            'wrapper_sha256':hashlib.sha256(wrapper.read_bytes()).hexdigest(),
            'binary_sha256':hashlib.sha256((out/'ft_slot1.exe').read_bytes()).hexdigest(),
            'rtl_model_sha256':hashlib.sha256(b''.join(p.read_bytes() for p in sorted(model.glob('*')) if p.suffix in ('.cpp','.h'))).hexdigest(),
            'scope':'PC simulation only; reference FPGA/firmware and R-Type project are read-only'}
    (out/'model.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
