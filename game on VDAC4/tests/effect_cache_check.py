"""Звук с кэшем эффектов побитово равен звуку без кэша на реальной последовательности событий."""
import ctypes as C, json, shutil, sys
from pathlib import Path
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
MUSIC,EFFECT,STOP_MUSIC,STOP_EFFECTS,STOP_GROUP=1,2,3,4,5

def bank(name,cache):
    src=ROOT/'build/native/Release/mslug_audio_bank_host.dll';copy=ROOT/f'build/native/Release/{name}.dll'
    shutil.copy2(src,copy);d=C.CDLL(str(copy))
    d.ms_bank_open.argtypes=[C.c_char_p];d.ms_bank_render.argtypes=[C.c_void_p,C.c_uint]
    assert d.ms_bank_open(str(ROOT/'build/assets/MSAUDIO.DAT').encode())
    d.ms_bank_cache(cache);return d

def main():
    log=ROOT/'build/audio/shadow.log'
    events=[tuple(int(x,16) if i==2 else int(x) for i,x in enumerate(l.split()[1:])) for l in log.read_text(errors='replace').splitlines() if l.startswith('[sound-event] ')]
    plain,cached=bank('ms_bank_plain',0),bank('ms_bank_cached',384*1024)
    a=np.zeros((256,2),'f4');b=np.zeros((256,2),'f4');sample=0;blocks=0;i=0
    end=events[-1][0]*44100//55555+44100
    while sample<end:
        while i<len(events) and events[i][0]*44100//55555<=sample:
            clock,kind,desc=events[i];i+=1
            for d in (plain,cached):
                if kind in (MUSIC,EFFECT):assert d.ms_bank_command(desc)
                elif kind==STOP_MUSIC:d.ms_bank_stop_music()
                elif kind==STOP_EFFECTS:d.ms_bank_stop_effects()
                elif kind==STOP_GROUP:d.ms_bank_stop_group(desc)
        assert plain.ms_bank_render(a.ctypes.data,256) and cached.ms_bank_render(b.ctypes.data,256)
        if not np.array_equal(a,b):print('DIFFERENT at sample',sample);sys.exit(1)
        sample+=256;blocks+=1
    report={'passed':True,'events':len(events),'blocks':blocks,'seconds':round(sample/44100,1),'cache_hits':cached.ms_bank_cache_hits()}
    (ROOT/'build/audio/effect-cache-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))

if __name__=='__main__':main()
