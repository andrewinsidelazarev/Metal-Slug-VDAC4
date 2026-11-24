"""Compare PCM cache implementations using identical retriggers and eight-voice mixes."""
import argparse,ctypes as C,hashlib,json,random
from pathlib import Path
from prepare_roms import ROOT

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--baseline',type=Path,required=True);p.add_argument('--candidate',type=Path,default=ROOT/'build/native/Release/mslug_audio_bank_host.dll');p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    records=json.loads((ROOT/'build/assets/MSAUDIO.json').read_text())['records']
    fx=[r for r in records if r['kind']==2 and any(t['frames'] for t in r['parts'])];music=next(r for r in records if r['kind']==1 and any(t['frames'] for t in r['parts']))
    results=[]
    for path in (a.baseline,a.candidate):
        d=C.CDLL(str(path.resolve()));d.ms_bank_open.argtypes=[C.c_char_p];d.ms_bank_render.argtypes=[C.c_void_p,C.c_uint];d.ms_bank_error.restype=C.c_char_p
        assert d.ms_bank_open(str(ROOT/'build/assets/MSAUDIO.DAT').encode()),d.ms_bank_error();d.ms_bank_cache(393216)
        out=(C.c_float*512)();digest=hashlib.sha256();frames=0;cases=[]
        def command(desc):assert d.ms_bank_command(desc),d.ms_bank_error()
        def render(n=256):
            nonlocal frames
            assert d.ms_bank_render(out,n),d.ms_bank_error();digest.update(C.string_at(out,n*8));frames+=n
        def stats():return {'reader_calls':d.ms_bank_reader_calls(),'reader_bytes':d.ms_bank_reader_bytes(),'cache_hits':d.ms_bank_cache_hits(),'cache_reads':d.ms_bank_cache_reads(),'fast_page_hits':getattr(d,'ms_bank_cache_fast_hits',lambda:0)()}
        def checkpoint(name):cases.append({'scenario':name,'frames':frames,'float32_sha256':digest.hexdigest(),**stats()})
        command(music['descriptor'])
        for repeat in range(6):
            for r in fx[:80]:
                d.ms_bank_stop_effects();command(r['descriptor'])
                for _ in range(8):render()
        checkpoint('Repeated short starts of 80 different effects')
        rng=random.Random(812)
        for block in range(5000):
            if block%3==0:command(fx[rng.randrange(len(fx))]['descriptor'])
            for _ in range(1):render()
        checkpoint('Overlapping voices and group replacements')
        d.ms_bank_stop_music()
        for r in fx:
            assert d.ms_bank_play(r['descriptor'],0),d.ms_bank_error()
            length=sum(t['frames'] for t in r['parts'])+257
            while length:take=min(length,256);render(take);length-=take
        checkpoint('Every effect, including clip tails and partial blocks')
        results.append({'implementation':str(path),'dll_sha256':hashlib.sha256(path.read_bytes()).hexdigest(),'cases':cases})
    for x,y in zip(results[0]['cases'],results[1]['cases']):assert x['frames']==y['frames'] and x['float32_sha256']==y['float32_sha256'],(x,y)
    report={'passed':True,'cache_bytes':393216,'effect_descriptors':len(fx),'identical_float32_stream':True,'implementations':results,
        'scope':'Same native AudioBank/foxen code, identical command schedule; file-reader counts, not measured SD/device timing'}
    a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
