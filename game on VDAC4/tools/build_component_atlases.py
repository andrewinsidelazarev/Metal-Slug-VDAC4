"""Pack existing lossless HQ recipes into whole 16-cell graphics atlases.

No image is resampled here. Payloads are copied from the verified xBRZ catalogue.
Runtime requests complete object/background/font working sets before drawing.
"""
import hashlib
import json
import struct
import zlib
from prepare_roms import ROOT


def main():
    source=ROOT/'build/assets/MSLUGHQ.DAT';raw=source.read_bytes()
    old=json.loads(source.with_suffix('.json').read_text())
    if hashlib.sha256(raw).hexdigest()!=old['sha256']:raise ValueError('Source HQ checksum')
    sets=[];groups=[];blank=bytearray();count_all=0
    for i,name in enumerate(('C4','FIXC','FIXB')):
        _,count,directory,w,h,sw,sh=struct.unpack_from('<8sIIIIII',raw,64+i*32)
        sets.append((name,count,w,h,sw,sh));empty=bytearray(count//8)
        for first in range(0,count,16):
            body=bytearray(32);seen={}
            for cell in range(16):
                at=struct.unpack_from('<I',raw,directory+(first+cell)*4)[0]
                if not at:empty[(first+cell)//8]|=1<<((first+cell)&7);continue
                if at not in seen:
                    packed,length=struct.unpack_from('<HH',raw,at)
                    if length!=w*h*2:raise ValueError('Cell dimensions')
                    seen[at]=len(body);body.extend(raw[at:at+4+packed]);body.extend(bytes(-len(body)%4))
                struct.pack_into('<H',body,cell*2,seen[at])
            if len(body)>65535:raise ValueError('Atlas too large')
            groups.append(body)
        blank.extend(empty);count_all+=count
    header=bytearray(2048);struct.pack_into('<8sIIIIII',header,0,b'MSHQATL2',2,2048,3,1,0,0)
    directory=2048;mask_at=directory+(len(groups)+1)*4;data_at=(mask_at+len(blank)+2047)&~2047
    struct.pack_into('<IIII',header,32,16,len(groups),mask_at,data_at)
    group_at=0
    for i,(name,count,w,h,sw,sh) in enumerate(sets):
        struct.pack_into('<8sIIIIII',header,64+i*32,name.encode(),count,group_at,w,h,sw,sh);group_at+=count//16
    output=ROOT/'build/assets/MSLUGAT.DAT';offsets=[]
    with output.with_suffix('.tmp').open('wb') as file:
        file.write(bytes(data_at))
        for body in groups:offsets.append(file.tell());file.write(body)
        offsets.append(file.tell());length=file.tell();struct.pack_into('<I',header,28,length)
        struct.pack_into('<I',header,24,zlib.crc32(header));file.seek(0);file.write(header)
        file.write(struct.pack(f'<{len(offsets)}I',*offsets));file.seek(mask_at);file.write(blank)
    output.with_suffix('.tmp').replace(output)
    report={**old,'format':'MSHQATL2','source_recipe_sha256':old['sha256'],'sha256':hashlib.sha256(output.read_bytes()).hexdigest(),
            'bytes':length,'cells_per_atlas':16,'atlases':len(groups),'largest_atlas_bytes':max(map(len,groups)),
            'transport':'whole component atlas sets; no per-cell file requests during drawing'}
    output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({k:report[k] for k in ('format','sha256','bytes','atlases','largest_atlas_bytes')},indent=2))


if __name__=='__main__':main()
