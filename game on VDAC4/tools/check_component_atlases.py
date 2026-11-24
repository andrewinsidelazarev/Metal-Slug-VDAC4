"""Prove every atlas cell is identical to the previously validated HQ recipe."""
import hashlib
import json
import struct
from prepare_roms import ROOT


def main():
    old_path=ROOT/'build/baseline-b46c2ebb/MSLUGHQ.DAT';old=old_path.read_bytes()
    checked=json.loads((ROOT/'build/hq-catalog/check-report.json').read_text())
    old_hash=hashlib.sha256(old).hexdigest()
    if not checked['passed'] or checked['sha256']!=old_hash:raise ValueError('Original complete recipe/font verification does not bind baseline')
    new=(ROOT/'build/assets/MSLUGAT.DAT').read_bytes();metadata=json.loads((ROOT/'build/assets/MSLUGAT.json').read_text())
    sha=hashlib.sha256(new).hexdigest()
    if sha!=metadata['sha256'] or not metadata['complete']:raise ValueError('Atlas checksum/complete flag')
    directory=struct.unpack_from('<8705I',new,2048);mask=struct.unpack_from('<I',new,40)[0]
    counts={};payload=hashlib.sha256();total=0
    for i,name in enumerate(('C4','FIXC','FIXB')):
        _,count,at,w,h,sw,sh=struct.unpack_from('<8sIIIIII',old,64+i*32)
        _,n,first,nw,nh,nsw,nsh=struct.unpack_from('<8sIIIIII',new,64+i*32)
        if (n,nw,nh,nsw,nsh)!=(count,w,h,sw,sh):raise ValueError('Atlas set geometry')
        for code in range(count):
            flat=(first*16)+code;start=directory[flat//16];end=directory[flat//16+1]
            if not 0<end-start<=65535:raise ValueError('Atlas extent')
            source=struct.unpack_from('<I',old,at+code*4)[0];dest=struct.unpack_from('<H',new,start+(code&15)*2)[0]
            blank=bool(new[mask+flat//8]&(1<<(flat&7)))
            if bool(source)!=bool(dest) or blank!=bool(not source):raise ValueError(f'Lost cell {name} {code}')
            if source:
                packed,length=struct.unpack_from('<HH',old,source);offset=start+dest
                if offset+packed+4>end or old[source:source+4+packed]!=new[offset:offset+4+packed]:raise ValueError(f'Changed HQ recipe {name} {code}')
                payload.update(old[source:source+4+packed])
            total+=1
        counts[name]=count
    report={'passed':True,'atlas_sha256':sha,'baseline_hq_sha256':old_hash,'cells':counts,'total_cells':total,'payload_sha256':payload.hexdigest(),
            'source_fix_ink_pixels':checked['source_fix_ink_pixels'],'runtime_missing_ink_pixels':checked['runtime_missing_ink_pixels'],
            'scope':'all cells byte-identical by native ID to the fully validated HQ/alpha/font recipes; placement changed, pixels unchanged'}
    (ROOT/'build/graphics/atlas-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))


if __name__=='__main__':main()
