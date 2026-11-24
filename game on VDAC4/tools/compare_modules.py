"""Verify module ABI + 2 KiB program paging against the saved verified frame trace."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
from prepare_roms import ROOT

def implementation():return hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in ('target/esp/main/modules.cpp','host/native_modules_bridge.cpp','tools/target_runtime.py','src/paged_rom.cpp','include/paged_rom.h','src/native_wait.c','include/native_wait.h'))).hexdigest()

def main():
    proof=subprocess.run([str(ROOT/'build/native/Release/native_wait_test.exe')],capture_output=True,text=True,check=True)
    folder=ROOT/'build/validation/native-paged'
    baseline=json.loads((folder/'report.json').read_text())
    if not baseline['passed'] or baseline['frames']!=19000:raise RuntimeError('Run compare_native.py first')
    env=os.environ.copy();trace=folder/'mslug_module_native.frames';env['MS_FRAME_AUDIT']=str(trace)
    executable=ROOT/'build/native/Release/mslug_module_native.exe'
    with (folder/'mslug_module_native.log').open('w') as log:
        subprocess.run([str(executable),'--headless','--rom-path',str(ROOT/'build/roms'),'--frames','19000',
                        '--input',str(ROOT/'third_party/metalslug/tests/play_long.txt')],cwd=ROOT,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
    reference=folder/'mslug_host.frames';a=reference.read_text().splitlines();b=trace.read_text().splitlines()
    mismatch=next((i for i,(x,y) in enumerate(zip(a,b)) if x!=y),None)
    report={'passed':len(a)==len(b)==19000 and mismatch is None,'frames':len(b),'first_mismatch':mismatch,
            'idle_wait_proof':proof.stdout.strip(),
            'implementation_sha256':implementation(),
            'reference_sha256':hashlib.sha256(reference.read_bytes()).hexdigest(),
            'executable_sha256':hashlib.sha256(executable.read_bytes()).hexdigest(),
            'program_cache_bytes':262144,'program_page_bytes':2048,
            'checks':baseline['checks'],'scope':'PC DLL code modules, first-mission/continues script; not hardware timing'}
    (folder/'modules-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))
    if not report['passed']:raise SystemExit('Code modules differ from verified trace')


if __name__=='__main__':main()
