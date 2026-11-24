"""Однопроходные P8/8888 и PALETTED4444 на одних снимках; RGB565 не используется."""
import argparse,json,struct
import numpy as np
from PIL import Image
from prepare_roms import ROOT
from fast_ft_check import render,validate

# Та же шкала раскрытия и округление, что в R-Type VDAC4 и модели FT.
expand=np.array([0,17,33,50,67,84,101,118,135,152,169,186,203,220,237,254],dtype=np.uint32)
nearest=((np.arange(256,dtype=np.uint32)*15+127)//254).clip(0,15)
alpha=expand.copy();alpha[15]=255
alpha_nearest=(np.arange(256,dtype=np.uint32)*15+127)//255

def compact(words):
    states={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,32,40,41,42,43,44}
    current={};out=[]
    for w in words:
        op=w>>24
        if op in (29,30,34,35,36):current.clear()
        if op==5 and current.get(5)!=w:
            for key in (1,7,8,40,41):current.pop(key,None)
        if op in states:
            if current.get(op)==w:continue
            current[op]=w
        out.append(w)
    return out

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',default='build/ft-perf/candidate-clear');p.add_argument('--output',default='build/ft-perf/formats');a=p.parse_args()
    checked=validate();base=ROOT/a.input;out=ROOT/a.output;out.mkdir(parents=True,exist_ok=True);rows=[]
    for frame in (950,1500,2000,3000,12000):
        src=base/f'frame-{frame}';original=src.with_suffix('.ramg').read_bytes();dl=src.with_suffix('.dl').read_bytes()
        notes={at:(size,kinds) for at,size,kinds in struct.iter_unpack('<III',src.with_suffix('.resources').read_bytes())}
        before=render(original,dl)
        for mode in ('8888','4444_hq','4444_all','8888_dedup','4444_hq_dedup'):
            precision=mode.removesuffix('_dedup')
            dest=out/mode;dest.mkdir(exist_ok=True);ram=bytearray(original);converted=set();palette=0;layout=0;source_layout=0;layout_index=None;layout_used=True;words=[]
            for word, in struct.iter_unpack('<I',dl):
                op=word>>24
                if op==5 and word&31:raise RuntimeError('Review multi-handle format conversion')
                if op==7:source_layout=layout=word;layout_index=len(words);layout_used=False
                if op==0x2a:palette=word&0x3fffff
                if word>>30==1:
                    fmt=(source_layout>>19)&31;chosen=fmt
                    if fmt==16 and precision!='8888':
                        size,kinds=notes[palette]
                        if not (kinds&16) and (precision=='4444_all' or not (kinds&8)):
                            if palette not in converted:
                                if size%4 or size>1024:raise RuntimeError('Invalid RGBA palette metadata')
                                colors=np.frombuffer(original[palette:palette+size],dtype='<u4')
                                packed=(alpha_nearest[colors>>24]<<12)|(nearest[(colors>>16)&255]<<8)|(nearest[(colors>>8)&255]<<4)|nearest[colors&255]
                                raw=packed.astype('<u2').tobytes();ram[palette:palette+len(raw)]=raw;converted.add(palette)
                            chosen=15
                    desired=(source_layout&~(31<<19))|(chosen<<19)
                    if desired!=layout:
                        if not layout_used:words[layout_index]=desired
                        else:words.append(desired);layout_index=len(words)-1
                        layout=desired
                    layout_used=True
                words.append(word)
            if mode.endswith('_dedup'):words=compact(words)
            packed=struct.pack(f'<{len(words)}I',*words);stem=dest/f'frame-{frame}';stem.with_suffix('.ramg').write_bytes(ram);stem.with_suffix('.dl').write_bytes(packed)
            image=render(ram,packed);difference=np.abs(before.astype(np.int16)-image.astype(np.int16));Image.fromarray(image).save(stem.with_suffix('.png'))
            row={'frame':frame,'format':mode,'palettes_converted':len(converted),'maximum_rgb_difference':int(difference.max()),
                 'mean_rgb_difference':float(difference.mean()),'changed_pixels':int(np.any(difference,axis=2).sum()),'dl_words':len(words)}
            if precision=='8888' and row['changed_pixels']:raise RuntimeError('8888 baseline changed')
            rows.append(row);print(json.dumps(row),flush=True)
    (out/'quality.json').write_text(json.dumps({'backend_validation':checked,'cases':rows,'scope':'format prototype only; indices and geometry retained; 4444 explicitly quantizes RGB/alpha'},indent=2)+'\n')

if __name__=='__main__':main()
