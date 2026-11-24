"""Validate every packed recipe and ink coverage of every FIX source pixel."""
import hashlib
import json
import struct
import zlib
import numpy as np
from prepare_roms import ROOT


def main():
    data=(ROOT/'build/assets/MSLUGHQ.DAT').read_bytes()
    manifest=json.loads((ROOT/'build/assets/MSLUGHQ.json').read_text())
    if not manifest['complete'] or hashlib.sha256(data).hexdigest()!=manifest['sha256']:raise ValueError('HQ hash/complete flag')
    native=(ROOT/'build/assets/MSLUG.DAT').read_bytes();catalog=json.loads((ROOT/'build/assets/MSLUG.json').read_text())
    unique={};counts={};missing=[];runtime_missing=[];ink_pixels=0
    for i,name in enumerate(('C4','FIXC','FIXB')):
        _,count,directory,w,h,sw,sh=struct.unpack_from('<8sIIIIII',data,64+i*32)
        section=catalog['sections'][name];raw=native[section['offset']:section['offset']+section['bytes']]
        counts[name]=count
        for code in range(count):
            at=struct.unpack_from('<I',data,directory+code*4)[0]
            if not at:
                stride=128 if i==0 else 64
                if any(raw[code*stride:(code+1)*stride]):raise ValueError(f'Nonblank source omitted: {name} {code}')
                continue
            if at not in unique:
                packed,length=struct.unpack_from('<HH',data,at)
                body=zlib.decompress(data[at+4:at+4+packed])
                if len(body)!=length or length!=w*h*2:raise ValueError('HQ record dimensions')
                unique[at]=body
            if i==0:continue
            pairs=np.frombuffer(unique[at],dtype='<u2').reshape(h,w)
            occupied=((pairs&15)!=0)|((pairs&0x0f00)!=0)
            pens=np.frombuffer(raw[code*64:(code+1)*64],dtype='uint8').reshape(8,8)
            for y,x in zip(*np.nonzero(pens)):
                ink_pixels+=1
                if not occupied[y*h//8:(y+1)*h//8,x*2:x*2+2].any():missing.append((name,code,int(x),int(y)))
            for phase in range(7):
                rows=[[] for _ in range(8)]
                edge=lambda y:y*15//7
                for logical in range(edge(phase),edge(phase+8)):
                    native_y=max(phase,min(phase+7,((logical*2+1)*7)//30))
                    row=native_y-phase;first=row*18//8;last=(row+1)*18//8
                    offset=max(0,logical-edge(native_y));extent=edge(native_y+1)-edge(native_y)
                    pos=min(last-first-1,(offset*2+1)*(last-first)//(extent*2))
                    rows[row].append(first+pos)
                for y,x in zip(*np.nonzero(pens)):
                    if not occupied[rows[y],x*2:x*2+2].any():runtime_missing.append((name,code,phase,int(x),int(y)))
    report={'passed':not missing and not runtime_missing,'sha256':manifest['sha256'],'cells':counts,'unique_records':len(unique),
            'source_fix_ink_pixels':ink_pixels,'missing_ink_pixels':len(missing),'examples':missing[:20],
            'runtime_missing_ink_pixels':len(runtime_missing),'runtime_examples':runtime_missing[:20],
            'scope':'full catalogue integrity, offline FIX coverage and all seven vertical grid phases; 1.6x grid checked separately'}
    (ROOT/'build/hq-catalog/check-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)


if __name__=='__main__':main()
