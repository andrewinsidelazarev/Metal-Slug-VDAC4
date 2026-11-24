"""Bit-compare the target audio player against the offline PCM reference hashes."""
import ctypes as C
import argparse
import hashlib
import json
import struct
from pathlib import Path
import numpy as np
from prepare_roms import ROOT


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--cache-bytes',type=int,default=0)
    p.add_argument('--bank',type=Path,default=ROOT/'build/assets/MSAUDIO.DAT')
    p.add_argument('--report',type=Path,default=ROOT/'build/audio/check-report.json');a=p.parse_args()
    manifest=json.loads(a.bank.with_suffix('.json').read_text())
    d=C.CDLL(str(ROOT/'build/native/Release/mslug_audio_bank_host.dll'))
    d.ms_bank_open.argtypes=[C.c_char_p];d.ms_bank_render.argtypes=[C.c_void_p,C.c_uint];d.ms_bank_error.restype=C.c_char_p
    if not d.ms_bank_open(str(a.bank).encode()):raise ValueError(d.ms_bank_error())
    d.ms_bank_prefetch_range.argtypes=[C.c_uint,C.POINTER(C.c_uint),C.POINTER(C.c_uint)]
    with a.bank.open('rb') as f:header=f.read(32768)
    calls=d.ms_bank_reader_calls()
    for i in range(len(manifest['records'])):
        row=struct.unpack_from('<12I',header,64+i*48);part=0 if row[6] else 1;at=C.c_uint();n=C.c_uint()
        found=d.ms_bank_prefetch_range(row[0],C.byref(at),C.byref(n));expected=row[5+part*3]
        assert bool(found)==bool(expected)
        if found:assert at.value==row[4+part*3] and n.value==min(8192,expected)
    assert not d.ms_bank_prefetch_range(0,C.byref(at),C.byref(n)) and d.ms_bank_reader_calls()==calls
    d.ms_bank_cache(a.cache_bytes)
    output=np.empty((256,2),'f4');frames=0;checks=0
    for record in manifest['records']:
        if not d.ms_bank_play(record['descriptor'],0):raise ValueError(d.ms_bank_error())
        parts=record['parts']+([record['parts'][1]] if record['loop'] else [])
        for part in parts:
            digest=hashlib.sha256();left=part['frames']
            while left:
                n=min(left,256)
                if not d.ms_bank_render(output.ctypes.data,n):raise ValueError(d.ms_bank_error())
                pcm=np.rint(output[:n]*32768).clip(-32768,32767).astype('<i2')
                if record['channels']==1:
                    if not np.array_equal(pcm[:,0],pcm[:,1]):raise ValueError('Mono channel mismatch')
                    pcm=pcm[:,0]
                digest.update(pcm.tobytes());left-=n;frames+=n
            if digest.hexdigest()!=part['pcm_sha256']:raise ValueError(f'PCM mismatch descriptor {record["descriptor"]:x}')
            checks+=1
        print(f'{record["descriptor"]:05x}: PCM and loop readback verified',flush=True)
    report={'passed':True,'audio_sha256':manifest['sha256'],'records':len(manifest['records']),'part_checks':checks,'stereo_frames':frames,
            'effect_cache_bytes':a.cache_bytes,'cache_hits':d.ms_bank_cache_hits(),'cache_reads':d.ms_bank_cache_reads(),
            'implementation_sha256':hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in ('src/audio_bank.cpp','include/audio_bank.h','third_party/foxen_flac/foxen-flac.c','third_party/foxen_flac/foxen-flac.h'))).hexdigest(),
            'scope':'same AudioBank code as ESP; every decoded sample including repeated bodies; no device timing claim'}
    a.report.write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))


if __name__=='__main__':main()
