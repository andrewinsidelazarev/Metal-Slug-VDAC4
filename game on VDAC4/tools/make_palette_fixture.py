"""Synthetic, ROM-free HQ recipes for palette-cache regression tests."""
import struct,zlib
from pathlib import Path
from prepare_roms import ROOT


def main():
    groups=8704;header=bytearray(2048);blank=bytearray(b'\xff'*(139264//8));blank[0]&=252
    recipes=[]
    for variant in range(2):
        words=[]
        for y in range(35):
            for x in range(32):
                if variant:
                    a=((1+x%15)<<4)|(1+y%15);b=((1+(x+y)%15)<<4)|(1+(x*3+y)%15)
                elif x<2 or x>29 or y<3 or y>31:a=b=0
                else:
                    a=((1+x%4)<<4)|(4+(y%3)*5);b=((5+x%4)<<4)|(4+(y%3)*4)
                words.append(a|(b<<8))
        raw=struct.pack('<1120H',*words);packed=zlib.compress(raw,9);recipes.append(struct.pack('<HH',len(packed),len(raw))+packed)
    body=bytearray(32)
    for i,data in enumerate(recipes):struct.pack_into('<H',body,i*2,len(body));body.extend(data);body.extend(bytes(-len(body)%4))
    mask_at=2048+(groups+1)*4;first=(mask_at+len(blank)+2047)&~2047
    data=bytearray(first);offsets=[]
    for g in range(groups):offsets.append(len(data));data.extend(body if not g else bytes(32))
    offsets.append(len(data));struct.pack_into('<8sIIIIII',header,0,b'MSHQATL2',2,2048,3,1,0,len(data))
    struct.pack_into('<IIII',header,32,16,groups,mask_at,first)
    for i,(name,count,start,w,h,n) in enumerate((('C4',131072,0,32,35,16),('FIXC',4096,8192,16,18,8),('FIXB',4096,8448,16,18,8))):
        struct.pack_into('<8sIIIIII',header,64+i*32,name.encode(),count,start,w,h,n,n)
    struct.pack_into('<I',header,24,zlib.crc32(header));data[:2048]=header
    struct.pack_into(f'<{len(offsets)}I',data,2048,*offsets);data[mask_at:mask_at+len(blank)]=blank
    path=ROOT/'build/native/fixtures/palette.dat';path.parent.mkdir(exist_ok=True,parents=True);path.write_bytes(data)


if __name__=='__main__':main()
