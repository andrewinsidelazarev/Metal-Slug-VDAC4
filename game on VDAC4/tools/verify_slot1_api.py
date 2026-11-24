"""Run the game command client against the real SLOT1 BL616 coprocessor code."""
import hashlib
import json
import subprocess
import re
from prepare_roms import ROOT

def implementation():
    source=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/BL616/copro'
    return hashlib.sha256(b''.join(p.read_bytes() for p in (ROOT/'src/ft_commands.cpp',ROOT/'include/ft_commands.h',ROOT/'tests/ft_commands_test.cpp',source/'ft_copro.c',source/'ft_inflate.c'))).hexdigest()

def main():
    result=subprocess.run([str(ROOT/'build/native/Release/ft_commands_test.exe')],cwd=ROOT,capture_output=True,text=True,timeout=30)
    writes=re.search(r'200 object programs, (\d+) bus writes',result.stdout)
    report={'passed':result.returncode==0,'implementation_sha256':implementation(),'batch_200_bus_writes':int(writes[1]) if writes else None,'checks':['2000 MEMCPY copies','DLSTART/APPEND from RAM_G','signed VERTEX_TRANSLATE_X/Y','DISPLAY/fence/LINE swap','200 object programs batched','FIFO wrap/credits/bounds','stalled fence'],
            'scope':'real BL616 ft_copro.c with simulated bus; no FPGA or firmware changes'}
    (ROOT/'build/graphics/copro-report.json').write_text(json.dumps(report,indent=2)+'\n');print(result.stdout+result.stderr);print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)

if __name__=='__main__':main()
