"""Офлайн-запись полного звука M1: IMA ADPCM музыки и PCM эффектов.

Uses the same ffmpeg FLAC options and independent readback as R-Type VDAC4.
The dispatch pointers are specific to the CRC-validated NGH-201 sound ROM.
"""
import argparse
import hashlib
import json
import struct
import subprocess
import sys
import zlib
from pathlib import Path
import numpy as np
from audio_capture import Capture,RATE
from prepare_roms import ROOT
from transcode_music import transcode
sys.path.insert(0,str(ROOT/'build/video-tools'))
import imageio_ffmpeg

OUTPUT_RATE=44100


def ffmpeg(args,data):
    return subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(),'-v','error',*args],input=data,capture_output=True,check=True).stdout


def resample(pcm):
    return ffmpeg(['-f','s16le','-ar',str(RATE),'-ac','2','-i','pipe:0','-ar',str(OUTPUT_RATE),'-f','s16le','pipe:1'],pcm.tobytes())


def flac(pcm,channels):
    packed=ffmpeg(['-f','s16le','-ar',str(OUTPUT_RATE),'-ac',str(channels),'-i','pipe:0','-c:a','flac',
                  '-frame_size','1024','-compression_level','5','-lpc_type','fixed','-f','flac','pipe:1'],pcm)
    at=4;streaminfo=None
    while True:
        kind=packed[at];length=int.from_bytes(packed[at+1:at+4],'big')
        if kind&127==0:streaminfo=packed[at+4:at+4+length]
        at+=4+length
        if kind&128:break
    assert len(streaminfo)==34
    packed=b'fLaC\x80\0\0\x22'+streaminfo+packed[at:]
    decoded=ffmpeg(['-i','pipe:0','-f','s16le','pipe:1'],packed)
    if decoded!=pcm:raise ValueError('FLAC independent PCM readback mismatch')
    return packed


def loop_points(marks,begin,minimum):
    seen={};previous=None
    times=marks[:,0];keys=(marks[:,1].astype('uint64')<<32)|marks[:,2]
    for sample,a,b,active in marks:
        key=int(a),int(b);sample=int(sample)
        if sample<begin or not active:continue
        if key==previous:continue
        previous=key
        if key in seen and sample-seen[key]>=minimum:
            first=seen[key];period=sample-first
            if sample+period>int(times[-1]):continue
            valid=True
            for delta in np.linspace(0,period,40,dtype='int64'):
                i=min(len(times)-1,int(np.searchsorted(times,first+delta)))
                j=min(len(times)-1,int(np.searchsorted(times,sample+delta)))
                if keys[i] not in keys[max(0,j-4):min(len(keys),j+5)]:valid=False;break
            if valid:return first,sample
        else:seen[key]=sample
    return None


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--music-codec',choices=('ima_adpcm','flac'),default='ima_adpcm')
    parser.add_argument('--effects-codec',choices=('ima_adpcm','pcm16'),default='ima_adpcm')
    parser.add_argument('--output',type=Path,default=ROOT/'build/assets/MSAUDIO.DAT')
    args=parser.parse_args()
    folder=ROOT/'build/audio/offline-native';folder.mkdir(parents=True,exist_ok=True)
    rom=(ROOT/'build/roms/201-m1.m1').read_bytes()
    sources=[ROOT/'build/native/Release/mslug_audio_capture.dll',*(ROOT/'build/roms'/p for p in ('201-m1.m1','sm1.sm1','201-v1.v1','201-v2.v2'))]
    identity=hashlib.sha256(b'MS-AUDIO-OFFLINE-v3-complete-native'+b''.join(hashlib.sha256(p.read_bytes()).digest() for p in sources)).hexdigest()
    entries={0x24de:(1,None,2),0x24f7:(2,None,15)}
    for i in range(13):entries[int.from_bytes(rom[0x815f+i*4:0x8162+i*4],'little')]=(1,None,0x20+i)
    for table,prefix,count in ((0x8472,16,224),(0x87f2,17,35)):
        for i in range(count):
            descriptor=int.from_bytes(rom[table+i*4:table+i*4+3],'little')
            if descriptor:
                if descriptor>=len(rom):raise ValueError('ROM descriptor bounds')
                entries.setdefault(descriptor,(2,prefix,0x20+i))
    # Полный микс создаётся только на ПК. ESP декодирует готовые записи.
    capture=Capture();capture.dll.ms_capture_adpcm_a_mix(63);records=[]
    for n,(descriptor,(kind,prefix,command)) in enumerate(sorted(entries.items())):
        key=f'{descriptor:05x}';stamp=folder/f'{key}.json'
        cached=json.loads(stamp.read_text()) if stamp.exists() else None
        if cached and cached.get('source_sha256')==identity and 'controls' in cached:
            records.append(cached);continue
        capture.reset();capture.dll.ms_capture_clear_actions();sample=RATE//2
        if prefix is not None:capture.command(prefix);capture.render(RATE//50);sample+=RATE//50
        capture.command(command);chunks=[];loop=None;quiet=False;begin=None
        limit=360 if kind==1 else 30
        for second in range(limit):
            chunk=capture.render(RATE);chunks.append(chunk)
            if begin is None and capture.dll.ms_capture_descriptor()==descriptor:begin=capture.dll.ms_capture_start()
            if begin is None and second>=1:raise ValueError(f'Driver did not dispatch {key}: {capture.dll.ms_capture_descriptor():x}')
            marks=capture.marks()
            if begin is not None and (kind==2 or second%5==4):loop=loop_points(marks,begin,RATE*(10 if kind==1 else .25))
            if loop and sample+len(chunks)*RATE>loop[1]+RATE//10:break
            tail=chunk[-RATE//3:].astype('i4')
            if second>=1 and np.max(np.abs(tail))<=4:
                quiet=True;break
        if begin is None or (not quiet and not loop):raise ValueError(f'No verified end/loop for {key} after {limit}s')
        pcm=np.concatenate(chunks);first=max(0,begin-sample)
        if loop:
            start,end=loop;intro=max(0,start-begin);last=end-sample
        else:
            occupied=np.flatnonzero(np.max(np.abs(pcm.astype('i4')),axis=1)>4)
            last=min(len(pcm),int(occupied[-1])+128) if len(occupied) else first+1;intro=0
        pcm=pcm[first:last];converted=np.frombuffer(resample(pcm),dtype='<i2').reshape(-1,2).copy()
        split=min(len(converted),round(intro*OUTPUT_RATE/RATE)) if loop else 0
        channels=1 if np.array_equal(converted[:,0],converted[:,1]) else 2
        if channels==1:converted=converted[:,0]
        parts=[]
        for part,body in enumerate((converted[:split],converted[split:])):
            raw=body.tobytes();encoded=flac(raw,channels) if kind==1 and len(body) else raw
            path=folder/f'{key}-{part}.bin';path.write_bytes(encoded)
            parts.append({'bytes':len(encoded),'frames':len(body),'pcm_sha256':hashlib.sha256(raw).hexdigest(),'file':path.name})
        import ctypes as C
        actions=np.empty((100000,4),dtype='<u4');capture.dll.ms_capture_actions.argtypes=[C.c_void_p,C.c_uint]
        action_count=capture.dll.ms_capture_actions(actions.ctypes.data,len(actions))
        controls=[{'sample':int(s)-begin,'kind':int(k),'group':int(d)} for s,k,d,g in actions[:action_count]
                  if int(s)>=begin and int(k) in (3,4,5) and (int(k)!=5 or int(d))]
        record={'descriptor':descriptor,'kind':kind,'prefix':prefix,'command':command,'group':int.from_bytes(rom[descriptor:descriptor+2],'little') if kind==2 else 0,'controls':controls,
                'loop':bool(loop),'channels':channels,'parts':parts,'source_sha256':identity,'loop_native_samples':list(loop) if loop else None}
        stamp.write_text(json.dumps(record,indent=2)+'\n');records.append(record)
        print(f'{n+1}/{len(entries)} {key} kind={kind} cmd={command:02x} frames={sum(p["frames"] for p in parts)} loop={bool(loop)}',flush=True)
    header_bytes=(64+len(records)*48+2047)&~2047;packed=bytearray(header_bytes)
    struct.pack_into('<8sIIIIII',packed,0,b'MSAUD001',1,header_bytes,OUTPUT_RATE,len(records),0,0)
    for i,record in enumerate(records):
        flags=record['kind']|(4 if record['loop'] else 0);row=[record['descriptor'],flags,record['group'],record['channels']]
        for part in record['parts']:
            raw=(folder/part['file']).read_bytes();row.extend((len(packed) if raw else 0,len(raw),part['frames']))
            packed.extend(raw);packed.extend(bytes(-len(packed)%2048))
        row.extend((0,0));struct.pack_into('<12I',packed,64+i*48,*row)
    struct.pack_into('<I',packed,28,len(packed));struct.pack_into('<I',packed,24,zlib.crc32(packed[:header_bytes]))
    report={'format':'MSAUD001','complete':True,'rate':OUTPUT_RATE,'bytes':len(packed),'source_sha256':identity,
            'sha256':hashlib.sha256(packed).hexdigest(),'music':sum(r['kind']==1 for r in records),'effects':sum(r['kind']==2 for r in records),'records':records}
    if args.music_codec!='flac' or args.effects_codec!='pcm16':
        packed=transcode(packed,report,args.music_codec,args.effects_codec)
    output=args.output;output.parent.mkdir(parents=True,exist_ok=True);temporary=output.with_suffix('.tmp')
    temporary.write_bytes(packed);temporary.replace(output)
    output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(f'Complete audio bank: {len(packed)} bytes',flush=True)


if __name__=='__main__':main()
