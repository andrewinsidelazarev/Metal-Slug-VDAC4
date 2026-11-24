"""Локальный прототип точного отсечения P8: сначала пиксели, затем RTL."""
import argparse,json,struct
from pathlib import Path
import numpy as np
from prepare_roms import ROOT
from fast_ft_check import render,validate
from compare_palette_formats import compact

def signed(n,bits):
    n&=(1<<bits)-1
    return n-(1<<bits) if n&(1<<(bits-1)) else n

def primitives(ram,words):
    state={1:0,7:0,8:0,21:256,22:0,23:0,24:0,25:256,26:0,27:0,28:0x400300,40:0,41:0,42:0,43:0,44:0}
    out=[]
    for at,w in enumerate(words):
        op=w>>24
        if w>>30!=1:
            if op in state:state[op]=w&0xffffff
            continue
        s=state;fmt=s[7]>>19&31;assert fmt in (15,16)
        assert not s[22] and not s[24] and not s[40] and not s[41]
        stride=s[7]>>9&1023;height=s[7]&511;bw=s[8]>>9&511;bh=s[8]&511
        vx=signed(w>>15,15)+signed(s[43],17);vy=signed(w,15)+signed(s[44],17)
        sx=s[27]>>11&2047;sy=s[27]&2047;sw=s[28]>>12&4095;sh=s[28]&4095
        x0=max(0,sx,(vx+15)>>4);x1=min(1024,sx+sw,(vx+15)//16+bw)
        y0=max(0,sy,(vy+15)>>4);y1=min(768,sy+sh,(vy+15)//16+bh)
        if x0>=x1 or y0>=y1:continue
        u=(((signed(s[21],17)*(np.arange(x0,x1)*16-vx))>>4)+signed(s[23],24))>>8
        v=(((signed(s[25],17)*(np.arange(y0,y1)*16-vy))>>4)+signed(s[26],24))>>8
        valid=(u[None,:]>=0)&(u[None,:]<stride)&(v[:,None]>=0)&(v[:,None]<height)
        source=s[1]&0x3fffff;palette=s[42]&0x3fffff
        data=np.frombuffer(ram[source:source+stride*height],dtype=np.uint8).reshape(height,stride)
        pens=data[np.clip(v,0,height-1)[:,None],np.clip(u,0,stride-1)[None,:]]
        if fmt==16:table=np.frombuffer(ram[palette:palette+1024],dtype='<u4')>>24
        else:
            table=np.frombuffer(ram[palette:palette+512],dtype='<u2')>>12
            table=np.where(table==15,255,table*17)
        alpha=table[pens];alpha=np.where(valid,alpha,0)
        out.append((at,(x0,y0,x1,y1),alpha,(sx,sy,sw,sh)))
    return out

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--input',type=Path,default=ROOT/'build/ft-perf/continuous-8888')
    p.add_argument('--output',type=Path,default=ROOT/'build/ft-perf/clip-probe');p.add_argument('--occlusion',action='store_true')
    p.add_argument('--frames',type=int,nargs='+',default=[950,1500,2000,3000,12000,14982]);a=p.parse_args()
    a.output.mkdir(parents=True,exist_ok=True);validate();rows=[]
    for frame in a.frames:
        stem=a.input/f'frame-{frame}';ram=stem.with_suffix('.ramg').read_bytes();original=stem.with_suffix('.dl').read_bytes()
        words=[w[0] for w in struct.iter_unpack('<I',original)];covered=np.zeros((768,1024),dtype=bool);edits={};saved=removed=0
        for at,(x0,y0,x1,y1),alpha,scissor in reversed(primitives(ram,words)):
            visible=(alpha>0)&(~covered[y0:y1,x0:x1] if a.occlusion else True)
            covered[y0:y1,x0:x1]|=alpha==255
            yy,xx=np.where(visible)
            if not len(xx):edits[at]=[];saved+=(x1-x0)*(y1-y0);removed+=1;continue
            l=x0+int(xx.min());r=x0+int(xx.max())+1;t=y0+int(yy.min());b=y0+int(yy.max())+1
            gain=(x1-x0)*(y1-y0)-(r-l)*(b-t)
            if gain<512:continue
            sx,sy,sw,sh=scissor;edits[at]=[0x1b000000|(l<<11)|t,0x1c000000|((r-l)<<12)|(b-t),words[at],0x1b000000|(sx<<11)|sy,0x1c000000|(sw<<12)|sh];saved+=gain
        changed=compact([v for at,w in enumerate(words) for v in edits.get(at,[w])]);raw=struct.pack(f'<{len(changed)}I',*changed)
        before=render(ram,original);after=render(ram,raw);different=int(np.any(before!=after,axis=2).sum())
        if different:raise RuntimeError((frame,different))
        dst=a.output/f'frame-{frame}';dst.with_suffix('.ramg').write_bytes(ram);dst.with_suffix('.dl').write_bytes(raw)
        row={'frame':frame,'saved_pixel_visits':saved,'removed_primitives':removed,'dl_words':len(changed),'different_pixels':different};print(json.dumps(row),flush=True);rows.append(row)
    (a.output/'report.json').write_text(json.dumps(rows,indent=2)+'\n')

if __name__=='__main__':main()
