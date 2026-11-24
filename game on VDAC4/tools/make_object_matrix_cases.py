"""Native scene fixtures for BL616 reflection, clipping, shrink and CELL quadrants."""
import argparse,hashlib,json,struct
from pathlib import Path

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('input',type=Path);p.add_argument('output',type=Path);a=p.parse_args()
    raw=a.input.read_bytes();h=struct.unpack_from('<16I',raw);assert raw[:8]==b'MSSCENE1' and len(raw)==h[15]
    v=list(struct.unpack_from('<65536H',raw,h[4]));orig=struct.unpack_from('<762I',raw,h[6]);x=y=rows=zx=root=0
    for n in range(381):
        ctl=v[0x8200+n];z=v[0x8000+n]
        if ctl&64:x=(x+zx+1)&511;zx=z>>8&15
        else:x=v[0x8400+n]>>7;y=(512-(ctl>>7))&511;rows=ctl&63;zx=z>>8&15;root=n
        writer=orig[n*2];kind=0 if 0x51000<=writer<0x52000 else 2 if n>=301 else 1
        if kind==1 and 0<rows<=4 and root==n and x<312 and x+zx+1>8 and any(((line+16-y)&511)<rows*16 for line in range(224)):break
    else:raise ValueError('No small visible actor in scene')
    a.output.mkdir(parents=True,exist_ok=True);cases=[]
    for i,(flip,x,zx,zy,yy) in enumerate([(0,7,15,255,None),(1,304,15,255,None),(2,8,15,255,None),(3,296,15,255,None),
                                        (1,7,7,127,None),(3,304,12,191,None),(3,200,7,127,170)]):
        data=bytearray(raw);words=v[:]
        for row in range(rows):words[n*64+row*2+1]=(words[n*64+row*2+1]&~3)|flip
        words[0x8400+n]=x<<7;words[0x8000+n]=(zx<<8)|zy
        if yy is not None:words[0x8200+n]=(((512-yy)&511)<<7)|(words[0x8200+n]&127)
        struct.pack_into('<65536H',data,h[4],*words);struct.pack_into('<I',data,12,31000+i)
        file=a.output/f'scene-{31000+i}.bin';file.write_bytes(data)
        cases.append({'frame':31000+i,'column':n,'flip':flip,'x':x,'zoom_x':zx,'zoom_y':zy,'y':yy,'sha256':hashlib.sha256(data).hexdigest()})
    report={'source_sha256':hashlib.sha256(raw).hexdigest(),'cases':cases,'scope':'Native descriptors only; reference images come from independent C4/FIX addressing'}
    (a.output/'cases.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
