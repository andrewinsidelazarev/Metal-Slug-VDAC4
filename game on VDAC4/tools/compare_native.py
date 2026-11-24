"""Compare the native-only paged target core with the verified PC runtime."""
import json
import os
from pathlib import Path
import subprocess
from concurrent.futures import ThreadPoolExecutor
from prepare_roms import ROOT


def main():
    out=ROOT/'build/validation/native-paged';out.mkdir(parents=True,exist_ok=True)
    def run(name):
        env=os.environ.copy();env['MS_FRAME_AUDIT']=str(out/(name+'.frames'))
        command=[str(ROOT/'build/native/Release'/f'{name}.exe'),'--headless','--rom-path',str(ROOT/'build/roms'),
                 '--frames','19000','--input',str(ROOT/'third_party/metalslug/tests/play_long.txt')]
        with (out/(name+'.log')).open('w',encoding='utf-8') as log:
            subprocess.run(command,cwd=ROOT,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
        return (out/(name+'.frames')).read_text().splitlines()
    with ThreadPoolExecutor(max_workers=2) as workers:
        a,b=list(workers.map(run,('mslug_host','mslug_paged_native')))
    mismatch=next((i for i,(x,y) in enumerate(zip(a,b)) if x!=y),None)
    passed=len(a)==len(b)==19000 and mismatch is None
    report={'passed':passed,'frames':len(a),'candidate_frames':len(b),'first_mismatch':mismatch,
            'checks':['full image','CPU registers/SR','68k cycles','RAM','backup RAM','VRAM','active palette','rolling stereo PCM'],
            'program_cache_bytes':32*16384,'dispatcher':'160 ROM pages, no interpreter or dense PC allocation',
            'scope':'PC only; fixed RTC; first-mission gameplay/continues script'}
    (out/'report.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
    print(json.dumps(report,indent=2))
    if not passed:
        if mismatch is not None: print('reference:',a[mismatch],'candidate:',b[mismatch])
        raise SystemExit('Native target core differs from the reference')


if __name__=='__main__':main()
