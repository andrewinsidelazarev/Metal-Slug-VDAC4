"""Упаковать формы P8 и точные границы в 4-КиБ-выровненный каталог DMA."""
import argparse,hashlib,json,struct,zlib
from pathlib import Path
from prepare_roms import ROOT

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('captures',type=Path,nargs='+');a=p.parse_args();entries={}
    for path in a.captures:
        with path.open('rb') as f:
            while h:=f.read(64):
                if len(h)!=64:raise ValueError('Truncated GPU metadata')
                w=struct.unpack('<16I',h);pixels=f.read(w[6]);assert len(pixels)==w[6]
                key=w[:6];value=(w,pixels)
                if key in entries:
                    old=entries[key];assert old[0]==w and old[1]==pixels,'Unstable GPU key'
                entries[key]=value
    count=len(entries);records_at=(64+16*count+4095)&~4095;begin=(records_at+64*count+4095)&~4095;payload=bytearray(begin);rows=[];index=[]
    for i,(key,(w,pixels)) in enumerate(sorted(entries.items())):
        n=(len(pixels)+511)&~511;at=(len(payload)+4095)&~4095 if n else 0
        if n:payload.extend(bytes(at-len(payload)));payload.extend(pixels);payload.extend(bytes(n-len(pixels)))
        row=struct.pack('<12I16s',*key,at,n,w[7],w[8],w[9],len(pixels),struct.pack('<4I',*w[10:14]));assert len(row)==64
        payload[records_at+i*64:records_at+(i+1)*64]=row
        hlo=(key[2]^(key[0]*2654435761)^(key[1]*0x85ebca6b))&0xffffffff;hhi=(key[3]^(key[0]*0xc2b2ae35)^(key[1]*0x9e3779b1))&0xffffffff
        index.append((hlo,hhi,i,zlib.crc32(row)))
        rows.append({'key':key,'offset':at,'bytes':n,'pixels':len(pixels)})
    for i,row in enumerate(sorted(index)):struct.pack_into('<4I',payload,64+i*16,*row)
    payload.extend(bytes(-len(payload)%4096));struct.pack_into('<8s9I',payload,0,b'MSNGPU01',2,64,count,begin,len(payload),zlib.crc32(payload[64:64+16*count]),count*16,records_at,16)
    out=ROOT/'build/assets/MSNGPU.DAT';out.write_bytes(payload)
    report={'format':'MSNGPU01','complete':True,'forms':count,'bytes':len(payload),'alignment':4096,'sha256':hashlib.sha256(payload).hexdigest(),'captures':[str(p) for p in a.captures]}
    out.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))

if __name__=='__main__':main()
