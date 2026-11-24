"""ROM-free working set larger than the HQ recipe cache."""
import struct,zlib
from prepare_roms import ROOT

def words(code):
    state=(0x9e3779b9 ^ (code*0x45d9f3b))&0xffffffff
    result=[]
    for _ in range(1120):
        state ^= (state<<13)&0xffffffff;state ^= state>>17;state ^= (state<<5)&0xffffffff
        result.append(state&65535)
    return struct.pack('<1120H',*result)

def main():
    groups=8704;header=bytearray(2048);blank=bytearray(b'\xff'*(139264//8))
    mask_at=2048+(groups+1)*4;first=(mask_at+len(blank)+2047)&~2047
    data=bytearray(first);offsets=[]
    for g in range(groups):
        offsets.append(len(data));body=bytearray(32)
        if g<768:
            for cell in (0,1):
                code=g*16+cell;blank[code//8]&=255^(1<<(code&7))
                raw=words(code);packed=zlib.compress(raw,9)
                struct.pack_into('<H',body,cell*2,len(body));body.extend(struct.pack('<HH',len(packed),len(raw))+packed)
                body.extend(bytes(-len(body)%4))
            # A later cell aliases an earlier record; offsets are not sorted.
            struct.pack_into('<H',body,4,struct.unpack_from('<H',body)[0]);blank[g*2]&=251
        data.extend(body)
    offsets.append(len(data));struct.pack_into('<8sIIIIII',header,0,b'MSHQATL2',2,2048,3,1,0,len(data))
    struct.pack_into('<IIII',header,32,16,groups,mask_at,first)
    for i,(name,count,start,w,h,n) in enumerate((('C4',131072,0,32,35,16),('FIXC',4096,8192,16,18,8),('FIXB',4096,8448,16,18,8))):
        struct.pack_into('<8sIIIIII',header,64+i*32,name.encode(),count,start,w,h,n,n)
    struct.pack_into('<I',header,24,zlib.crc32(header));data[:2048]=header
    struct.pack_into(f'<{len(offsets)}I',data,2048,*offsets);data[mask_at:mask_at+len(blank)]=blank
    path=ROOT/'build/native/fixtures/hq-stress.dat';path.parent.mkdir(exist_ok=True,parents=True);path.write_bytes(data)

if __name__=='__main__':main()
