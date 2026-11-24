"""Independent PCM oracle for concurrent effects, group stops and music mixing."""
import ctypes as C
import argparse
import json
from pathlib import Path
import struct
import sys
import numpy as np
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from transcode_music import ffmpeg, ima_wave, IMA, IMA_EFFECT, FLAC


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--bank',type=Path,default=ROOT/'build/assets/MSAUDIO.DAT')
    p.add_argument('--report',type=Path,default=ROOT/'build/audio/mix-report.json');args=p.parse_args()
    manifest=json.loads(args.bank.with_suffix('.json').read_text());rows=manifest['records']
    with args.bank.open('rb') as bank_file:header=bank_file.read(32768)
    index={}
    for i in range(len(rows)):
        entry=struct.unpack_from('<12I',header,64+48*i)
        index[entry[0]]=entry
    d=C.CDLL(str(ROOT/'build/native/Release/mslug_audio_bank_host.dll'))
    d.ms_bank_open.argtypes=[C.c_char_p];d.ms_bank_render.argtypes=[C.c_void_p,C.c_uint]
    assert d.ms_bank_open(str(args.bank).encode())
    out=np.empty((256,2),'f4')
    def pcm(row):
        parts=[]
        entry=index[row['descriptor']];channels=row['channels'];codec=entry[1]&11
        with args.bank.open('rb') as bank_file:
            for i in range(2):
                offset,size,frames=entry[4+3*i:7+3*i]
                if not frames:continue
                bank_file.seek(offset);raw=bank_file.read(size)
                if codec in (IMA,IMA_EFFECT):raw=ima_wave(raw,channels,frames)
                if codec in (FLAC,IMA,IMA_EFFECT):raw=ffmpeg('-i','pipe:0','-f','s16le','pipe:1',data=raw)[:frames*channels*2]
                values=np.frombuffer(raw,'<i2').reshape(-1,channels)
                parts.append(np.repeat(values,2,axis=1) if channels==1 else values)
        return np.concatenate(parts).astype('f4')/32768
    def render(expected):
        assert d.ms_bank_render(out.ctypes.data,256)
        assert np.allclose(out,expected,atol=1/32768,rtol=0),float(np.max(abs(out-expected)))
    effects=[r for r in rows if r['kind']==2 and sum(p['frames'] for p in r['parts'])>4096 and not r['loop'] and r['group']]
    a=next(r for r in effects if np.max(abs(pcm(r)[:2048]))>1/32768)
    b=next(r for r in effects if r['group']!=a['group'] and np.max(abs(pcm(r)[:2048]))>1/32768)
    x,y=pcm(a),pcm(b)
    assert d.ms_bank_play(a['descriptor'],0) and d.ms_bank_command(b['descriptor'])
    for at in range(0,2048,256):render(x[at:at+256]+y[at:at+256])
    d.ms_bank_stop_group(a['group']);render(y[2048:2304])
    assert d.ms_bank_play(a['descriptor'],0)
    for at in range(0,2048,256):render(x[at:at+256])
    assert d.ms_bank_command(a['descriptor']);render(x[:256])
    song=next(r for r in rows if r['kind']==1 and r['command']==0x21);music=pcm(song)
    assert d.ms_bank_play(song['descriptor'],44100) and d.ms_bank_command(a['descriptor'])
    for at in range(0,2048,256):render(music[44100+at:44356+at]+x[at:at+256])
    one_shot=next(r for r in rows if r['kind']==1 and not r['loop'])
    assert d.ms_bank_play(one_shot['descriptor'],sum(p['frames'] for p in one_shot['parts'])+44100)
    render(np.zeros((256,2),'f4'))
    skip=song['parts'][0]['frames']+song['parts'][1]['frames']*100+1000
    assert d.ms_bank_play(song['descriptor'],skip)
    start=song['parts'][0]['frames']+1000;render(music[start:start+256])
    intro,body=[p['frames'] for p in song['parts']]
    for start in sorted({0,1,1016,1017,max(0,intro-1),intro,intro+1,intro+body-1}):
        assert d.ms_bank_play(song['descriptor'],start)
        expected=music[start:start+256]
        if len(expected)<256:expected=np.concatenate((expected,music[intro:intro+256-len(expected)]))
        render(expected)
    report={'passed':True,'audio_sha256':manifest['sha256'],'checks':['two concurrent effects','group stop leaves other voice','same group retrigger','music seek plus effect'],
            'seek_checks':['expired one-shot is silent','loop seek skips whole past cycles','seek across IMA, intro and loop boundaries'],
            'scope':'independent prepared PCM sum, tolerance one PCM16 unit; no device timing claim'}
    args.report.write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))


if __name__=='__main__':main()
