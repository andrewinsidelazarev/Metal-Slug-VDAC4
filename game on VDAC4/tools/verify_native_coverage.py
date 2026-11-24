"""Regress the actual 092252 attract crash plus the existing gameplay script."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import re
import subprocess
import os
from prepare_roms import ROOT
from make_autoplay_input import main as autoplay_input

# Fully translated upstream dispatcher, without the target's wait-loop
# optimization. New pages separately pass independent Musashi CPU/bus replay.
# A mixed interpreter/native profile uses a different instruction-cycle model.
AUTOPLAY_REFERENCE='e6109fe464b23fa9f19af72b6946ef087ccaca221f661db5b7888ec18273bcff'


def run(case):
    name,frames,extra=case
    env=os.environ.copy();trace=ROOT/'build/autoplay-native-fixed.frames'
    if name=='autoplay':env['MS_FRAME_AUDIT']=str(trace)
    result=subprocess.run([str(ROOT/'build/native/Release/mslug_module_native.exe'),'--headless','--rom-path','build/roms','--frames',str(frames),*extra],cwd=ROOT,env=env,capture_output=True,text=True,timeout=600 if name=='autoplay' else 240)
    output=result.stdout+result.stderr;(ROOT/f'build/coverage-{name}.log').write_text(output)
    counts=re.findall(r'interpreted instructions (\d+), (\d+) uncovered entry points',output)
    row={'case':name,'frames':frames,'passed':result.returncode==0 and counts==[('0','0')]}
    if name=='autoplay':
        digest=hashlib.sha256(trace.read_bytes()).hexdigest() if trace.exists() else ''
        row.update(trace_sha256=digest,reference_sha256=AUTOPLAY_REFERENCE,
                   input_sha256=hashlib.sha256((ROOT/'build/autoplay-right.txt').read_bytes()).hexdigest())
        row['passed']=row['passed'] and digest==AUTOPLAY_REFERENCE
    return row


def main():
    autoplay_input()
    cases=[('attract',30000,[]),('gameplay',19000,['--input','third_party/metalslug/tests/play_long.txt']),
           ('autoplay',120000,['--input','build/autoplay-right.txt'])]
    with ThreadPoolExecutor(max_workers=2) as pool:rows=list(pool.map(run,cases))
    hashes={f'MSCODE{i}.ELF':hashlib.sha256((ROOT/f'build/esp/MSCODE{i}.ELF').read_bytes()).hexdigest() for i in range(4)}
    before=(ROOT/'build/attract-native-before.log').read_text()
    late=ROOT/'build/regression/autoplay-bb778424/native-before.log'
    late_ok=not late.exists() or 'no executable entry at 091BD4' in late.read_text()
    report={'passed':all(r['passed'] for r in rows) and 'no executable entry at 092252' in before and late_ok,
            'regression':'saved native paths reproduce 092252 and 091BD4; union retains attract/gameplay/long restart coverage',
            'cases':rows,'code_elf_sha256':hashes,'scope':'native host module ABI/ROM scenario coverage; actual Xtensa execution checked separately'}
    (ROOT/'build/native-coverage.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)


if __name__=='__main__':main()
