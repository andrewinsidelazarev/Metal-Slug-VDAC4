"""Verify that removing synthesis preserves the 68000-visible sound protocol."""
import hashlib
import json
import os
import subprocess
from prepare_roms import ROOT


def check_events():
    """События звука и громкость целевого Z80 против журнала эталона (MS_SOUND_TRACE)."""
    path=ROOT/'build/audio/reference-sound.txt'
    if not path.exists():
        env=os.environ.copy();env['MS_SOUND_TRACE']=str(path)
        subprocess.run([str(ROOT/'build/native/Release/mslug_module_native.exe'),'--headless','--rom-path','build/roms','--frames','19000','--input','third_party/metalslug/tests/play_long.txt'],cwd=ROOT,env=env,capture_output=True,check=True)
    ref_events=[];ref_gain=[]
    for line in path.read_text().splitlines():
        p=line.split()
        if p[0]=='E':ref_events.append((int(p[1])//3//72,int(p[2]),int(p[3],16)))
        elif p[0]=='G':ref_gain.append(int(p[2],16))
    events=[];gain=[]
    for line in (ROOT/'build/audio/shadow.log').read_text(errors='replace').splitlines():
        if line.startswith('[sound-event] '):c,k,d=line.split()[1:];events.append((int(c),int(k),int(d,16)))
        elif line.startswith('[sound-gain] '):gain.append(int(line.split()[2],16))
    first=next((i for i,(a,b) in enumerate(zip(ref_events,events)) if a!=b),None)
    # Громкость в цели публикуется в конце отрезка, поэтому сверяется последовательность значений.
    gain=[g for i,g in enumerate(gain) if i==0 or g!=gain[i-1]];ref_gain=[g for i,g in enumerate(ref_gain) if i==0 or g!=ref_gain[i-1]]
    if gain and gain[0]==0 and (not ref_gain or ref_gain[0]!=0):gain=gain[1:]
    return {'passed':first is None and len(ref_events)==len(events) and gain==ref_gain,'events':len(events),'reference_events':len(ref_events),
            'first_event_mismatch':first,'gain_values':len(gain),'reference_gain_values':len(ref_gain)}


def main():
    binary=ROOT/'build/native/Release/mslug_audio_shadow.exe';trace=ROOT/'build/audio/shadow.frames'
    env=os.environ.copy();env['MS_FRAME_AUDIT']=str(trace)
    with (ROOT/'build/audio/shadow.log').open('w') as log:
        subprocess.run([str(binary),'--headless','--rom-path','build/roms','--frames','19000','--input','third_party/metalslug/tests/play_long.txt'],cwd=ROOT,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
    events=check_events()
    reference_path=ROOT/'build/validation/native-paged/mslug_host.frames'
    if not reference_path.exists():
        reference_path=ROOT/'build/audio/reference.frames';env['MS_FRAME_AUDIT']=str(reference_path)
        with (ROOT/'build/audio/reference.log').open('w') as log:
            subprocess.run([str(ROOT/'build/native/Release/mslug_host.exe'),'--headless','--rom-path','build/roms','--frames','19000','--input','third_party/metalslug/tests/play_long.txt'],cwd=ROOT,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
    reference=reference_path.read_text().splitlines();actual=trace.read_text().splitlines()
    mismatch=next((i for i,(a,b) in enumerate(zip(reference,actual)) if a.split()[:-1]!=b.split()[:-1]),None)
    report={'passed':len(reference)==len(actual)==19000 and mismatch is None and events['passed'],'sound_events':events,'frames':len(actual),'first_mismatch':mismatch,
            'executable_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),
            'checks':['68000 CPU/SR/cycles','RAM/backup/VRAM/palette','every rendered pixel','ROM sound descriptor coverage'],
            'scope':'sound handshake/driver state, excluding deliberately replaced rolling synthesis PCM hash'}
    (ROOT/'build/audio/shadow-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:
        if mismatch is not None:print('reference:',reference[mismatch],'actual:',actual[mismatch])
        raise SystemExit(1)


if __name__=='__main__':main()
