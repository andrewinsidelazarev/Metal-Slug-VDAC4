"""Нативные C++ команды звука против действий исходного M1 на ПК."""
import ctypes as C,json,hashlib
import numpy as np
from prepare_roms import ROOT
from audio_capture import Capture,RATE

def main():
    dll=C.CDLL(str(ROOT/'build/optimization-20261116/native_sound_probe.dll'))
    dll.native_start.argtypes=[C.c_void_p,C.c_uint];dll.native_actions.argtypes=[C.c_void_p,C.c_uint]
    rom=(ROOT/'build/roms/201-m1.m1').read_bytes();memory=C.create_string_buffer(rom)
    ref=Capture();ref.dll.ms_capture_actions.argtypes=[C.c_void_p,C.c_uint]
    actions=np.zeros((1000,4),dtype='<u4');actual=np.zeros((1000,3),dtype='<u4');rows=[]
    cases=[[0,0x20+i] for i in range(13)]+[[2],[15],[4],[5],[6]]
    cases += [[prefix,value] for prefix,count in ((16,224),(17,35)) for value in range(0x20,0x20+count)]
    cases += [[0x0c,0x10,0x25],[0x10,0x25,0x26,0x0f,0x27],[0,0x21,5,0,0x22,4]]
    for commands in cases:
        ref.reset();ref.dll.ms_capture_clear_actions();dll.native_start(memory,len(rom))
        clock=RATE//2
        for v in commands:
            ref.command(v);dll.native_command(v,clock);ref.render(RATE//50);clock+=RATE//50
        ref.render(RATE//10)
        n=ref.dll.ms_capture_actions(actions.ctypes.data,len(actions));m=dll.native_actions(actual.ctypes.data,len(actual))
        expected=[tuple(map(int,r[1:3])) for r in actions[:n]];got=[tuple(map(int,r[:2])) for r in actual[:m]]
        # Запуск новой музыки M1 сам вызывает STOP_MUSIC; AudioBank::play делает
        # ту же замену атомарно. Эти внутренние STOP перед MUSIC сворачиваются.
        def logical(events):
            out=[]
            for i,e in enumerate(events):
                if e==(3,0) and i+1<len(events) and events[i+1][0]==1:continue
                if e==(5,0):continue
                if e[0]==5 and i+1<len(events) and events[i+1][0]==2:
                    d=events[i+1][1];own=int.from_bytes(rom[d:d+2],'little')
                    if e[1]==own:continue
                out.append(e)
            return out
        ok=logical(expected)==logical(got);rows.append({'commands':commands,'passed':ok,'reference':expected,'native':got})
        if not ok:print(json.dumps(rows[-1]),flush=True)
    fades=[]
    for speed in (1,4,16,32,64):
        ref.reset();dll.native_start(memory,len(rom));clock=RATE//2
        def send(value):
            nonlocal clock
            ref.command(value);dll.native_command(value,clock)
            ref.render(1000);clock+=1000;dll.native_advance(clock)
        send(0);send(0x20);send(10)
        ref.command(0x20+speed);dll.native_command(0x20+speed,clock)
        errors=[]
        for i in range(167):
            ref.render(333);clock+=333;dll.native_advance(clock)
            errors.append(abs(int(ref.dll.ms_capture_ram(5))-(255-int(dll.native_gain()))))
        # Both implementations quantize gain to 8 bits. The M1 timer phase
        # may differ by one tick at the command boundary.
        fadeout=max(errors)
        send(11)
        ref.command(0x20+speed);dll.native_command(0x20+speed,clock)
        ref.render(666);clock+=666;dll.native_advance(clock)
        restore=abs(int(ref.dll.ms_capture_ram(5))-(255-int(dll.native_gain())))
        fades.append({'speed':speed,'fadeout_max_gain_error_255':fadeout,'restore_error_255':restore,'passed':fadeout<=1 and restore==0})
    report={'passed':all(r['passed'] for r in rows+fades),'cases':rows,'fades':fades,'scope':'all supported music/effect commands, prefix persistence, stop groups and gain envelopes; independent original ROM driver on PC'}
    report['implementation_sha256']=hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in ('src/native_sound.cpp','include/native_sound.h','include/native_sound_controls.h','tests/native_sound_probe.cpp'))).hexdigest()
    report['probe_sha256']=hashlib.sha256((ROOT/'build/optimization-20261116/native_sound_probe.dll').read_bytes()).hexdigest()
    (ROOT/'build/optimization-20261116/native-sound-commands.json').write_text(json.dumps(report,indent=2)+'\n')
    print('Native command cases:',len(rows),'failed:',sum(not r['passed'] for r in rows))
    print('Native gain envelopes:',json.dumps(fades))
    if not report['passed']:raise SystemExit(1)

if __name__=='__main__':main()
