"""Exercise the actual ESP frontend sources with a threaded SDK/SD/FT test rig."""
import hashlib
import json
import re
import subprocess
from prepare_roms import ROOT


def main():
    binary=ROOT/'build/native/Release/module_integration.exe'
    result=subprocess.run([str(binary)],cwd=ROOT,capture_output=True,text=True,timeout=90)
    (ROOT/'build/integration.log').write_text(result.stdout+result.stderr)
    runs=re.findall(r'Integration passed: frames=(\d+) pictures=(\d+) PCM=(\d+) reads=(\d+) peak tracked=(\d+)',result.stdout)
    regression='Reproduced old NATIVE MODULE LOAD: CODE0 evicted' in result.stdout
    sequential=result.stdout.count('Sequential module boot: four relocated modules')==2
    stacks=re.findall(r'Internal task stack budget: peak (\d+)/(\d+) bytes, (\d+) tasks',result.stdout)
    stack_ok=len(stacks)==2 and all(int(peak)<=int(limit)==20480 and int(count)==4 for peak,limit,count in stacks)
    cancelled=list(map(int,re.findall(r'Cancelled E4: (\d+) queued requests rejected after F12',result.stdout)))
    cancel_ok=len(cancelled)==2 and all(n>0 for n in cancelled)
    report={'passed':result.returncode==0 and len(runs)==2 and regression and sequential and stack_ok and cancel_ok,
            'flash_cache_regression':regression,'sequential_flash_boot':sequential,'flash_capacity_bytes':1536*1024,
            'internal_stack_budget_bytes':20480,'internal_stack_budget_passed':stack_ok,
            'cancelled_pending_io_rejected':cancel_ok,'cancelled_requests_per_run':cancelled,
            'executable_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),
            'runs':[dict(zip(('frames','pictures','pcm_frames','dat_requests','tracked_peak_bytes'),map(int,row))) for row in runs],
            'checks':['20 KiB internal task stack budget including main, asset worker, logic and FLAC audio; release on exit',
                      'real firmware ZmCache and ELF validator','old boot fails after flash eviction','sequential upload/relocation in 1536 KiB cache',
                      'repeated CMD78 polls during relocation','real app entry/commands','four separate code DLLs','fragmented asynchronous DAT','first-mission gameplay',
                      'FT takeover without reset; delayed 17 ms swap acknowledgement; release on exit',
                      'protected current/previous RAM_G banks','whole graphics atlas jobs and resident-only cell lookup',
                      'SLOT1 DLSTART/APPEND, object translation and SWAP','stereo PCM bounds','M make/break','F12 cancellation and task joins','second start after unload'],
            'scope':'PC fake public SDK; no ESP timing, SD hardware or I2S quality validation'}
    (ROOT/'build/integration/report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(result.stdout+result.stderr)


if __name__=='__main__':main()
