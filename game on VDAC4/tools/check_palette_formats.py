"""Реальный renderer PALETTED4444 против независимо округлённого 8888."""
import argparse,hashlib,json,struct
from pathlib import Path
import numpy as np
from PIL import Image
from prepare_roms import ROOT
from fast_ft_check import render,validate

expand=np.array([0,17,33,50,67,84,101,118,135,152,169,186,203,220,237,254],dtype=np.uint32)
alpha=expand.copy();alpha[15]=255

def oracle(stem):
    ram=bytearray(stem.with_suffix('.ramg').read_bytes());dl=stem.with_suffix('.dl').read_bytes()
    notes={at:(size,kinds) for at,size,kinds in struct.iter_unpack('<III',stem.with_suffix('.resources').read_bytes())}
    palettes=set();palette=0;fmt=0
    for word, in struct.iter_unpack('<I',dl):
        op=word>>24
        if op==7:fmt=(word>>19)&31
        if op==42:palette=word&0x3fffff
        if word>>30==1 and fmt==16:
            size,kinds=notes[palette]
            if kinds&24 or palette in palettes:continue
            palettes.add(palette)
            colors=np.frombuffer(bytes(ram[palette:palette+size]),dtype='<u4')
            a=(colors>>24)*15;an=(a+127)//255
            rn=(((colors>>16)&255)*15+127)//254
            gn=(((colors>>8)&255)*15+127)//254
            bn=((colors&255)*15+127)//254
            rounded=(alpha[an]<<24)|(expand[rn]<<16)|(expand[gn]<<8)|expand[bn]
            rounded[an==0]=0
            ram[palette:palette+size]=rounded.astype('<u4').tobytes()
    return ram,dl,len(palettes)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--reference',type=Path,default=ROOT/'build/ft-perf/continuous-8888')
    p.add_argument('--candidate',type=Path,default=ROOT/'build/ft-perf/continuous-4444')
    p.add_argument('--output',type=Path,default=ROOT/'build/ft-perf/palette-formats')
    p.add_argument('--frames',type=int,nargs='+',default=[950,1500,2000,3000,12000,14982])
    a=p.parse_args();a.output.mkdir(parents=True,exist_ok=True);checked=validate();rows=[]
    for frame in a.frames:
        src=a.reference/f'frame-{frame}';dst=a.candidate/f'frame-{frame}'
        memory,words,palettes=oracle(src);expected=render(memory,words)
        raw=dst.with_suffix('.ramg').read_bytes();dl=dst.with_suffix('.dl').read_bytes();actual=render(raw,dl)
        full=render(src.with_suffix('.ramg').read_bytes(),src.with_suffix('.dl').read_bytes())
        diff=np.abs(full.astype(np.int16)-actual.astype(np.int16));bad=np.any(actual!=expected,axis=2)
        Image.fromarray(actual).save(a.output/f'frame-{frame}.png')
        if bad.any():Image.fromarray(np.abs(actual.astype(np.int16)-expected.astype(np.int16)).astype(np.uint8)).save(a.output/f'difference-{frame}.png')
        row={'frame':frame,'oracle_different_pixels':int(bad.sum()),'quantized_palettes':palettes,
             'maximum_rgb_quantization_difference':int(diff.max()),'mean_rgb_quantization_difference':float(diff.mean()),
             'dl_words':len(dl)//4,'ramg_sha256':hashlib.sha256(raw).hexdigest(),'dl_sha256':hashlib.sha256(dl).hexdigest()}
        rows.append(row);print(json.dumps(row),flush=True)
    report={'passed':all(r['oracle_different_pixels']==0 for r in rows),'backend_validation':checked,'cases':rows,
            'scope':'actual 4444 renderer incl palette dedup/cropping vs independently rounded and expanded 8888 oracle; fonts/backdrop retain 8888; not zero quantization loss'}
    (a.output/'report.json').write_text(json.dumps(report,indent=2)+'\n')
    if not report['passed']:raise SystemExit(1)

if __name__=='__main__':main()
