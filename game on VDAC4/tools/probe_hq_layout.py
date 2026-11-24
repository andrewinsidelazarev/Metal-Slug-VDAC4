"""Сверяет выравнивание строк P8 без изменения формата, пикселей и порядка."""
import argparse,json,struct
from pathlib import Path
import numpy as np
from prepare_roms import ROOT
from fast_ft_check import render,validate
from compare_palette_formats import compact

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,default=ROOT/'build/ft-perf/continuous-4444-fixed')
    p.add_argument('--output',type=Path,default=ROOT/'build/ft-perf/layout-probe');p.add_argument('--frames',type=int,nargs='+',default=[950,14982]);a=p.parse_args()
    validate();rows=[]
    for frame in a.frames:
        stem=a.input/f'frame-{frame}';original=stem.with_suffix('.ramg').read_bytes();raw=stem.with_suffix('.dl').read_bytes()
        notes={at:size for at,size,kinds in struct.iter_unpack('<III',stem.with_suffix('.resources').read_bytes())};before=render(original,raw)
        for alignment in (4,16,32,64):
            ram=bytearray(3*1024*1024);end=0x10000;images={};palettes={};source=palette=layout=0;words=[]
            def allocate(data,align=32):
                nonlocal end
                at=(end+align-1)&~(align-1);end=at+len(data);assert end<=len(ram)
                ram[at:end]=data;return at
            for word, in struct.iter_unpack('<I',raw):
                op=word>>24
                if op==1:source=word&0x3fffff;continue
                if op==7:layout=word;continue
                if op==42:palette=word&0x3fffff;continue
                if word>>30==1:
                    fmt=layout>>19&31;stride=layout>>9&1023;height=layout&511;assert fmt in (15,16)
                    if palette not in palettes:palettes[palette]=allocate(original[palette:palette+notes[palette]])
                    key=source,stride
                    if key not in images:
                        size=notes[source];assert size%stride==0
                        ns=(stride+alignment-1)//alignment*alignment;data=bytearray(ns*(size//stride))
                        for y in range(size//stride):data[y*ns:y*ns+stride]=original[source+y*stride:source+(y+1)*stride]
                        images[key]=allocate(data),ns
                    at,ns=images[key]
                    words.extend([0x01000000|at,(layout&~(1023<<9))|(ns<<9),0x2a000000|palettes[palette]])
                words.append(word)
            words=compact(words);dl=struct.pack(f'<{len(words)}I',*words);different=int(np.any(before!=render(ram,dl),axis=2).sum());assert not different
            dest=a.output/f'row-{alignment}';dest.mkdir(parents=True,exist_ok=True);dst=dest/f'frame-{frame}';dst.with_suffix('.ramg').write_bytes(ram);dst.with_suffix('.dl').write_bytes(dl)
            row={'frame':frame,'row_alignment':alignment,'highest_byte':end,'dl_words':len(words),'different_pixels':different};rows.append(row);print(json.dumps(row),flush=True)
    (a.output/'report.json').write_text(json.dumps(rows,indent=2)+'\n')

if __name__=='__main__':main()
