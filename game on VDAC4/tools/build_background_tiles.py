"""Prepare immutable background tile banks for BL616 ring-plane composition.

Each 4 KiB bank contains sixteen row-major P8 palette-slot variants. An Evo
512-byte DMA loads a pair; BL616 copies rows to a persistent 512x256 plane.
This is a native-index development pack, not the required HQ release pack.
"""
import argparse, hashlib, json, struct
from pathlib import Path
import numpy as np
from prepare_roms import ROOT
from build_object_sources import records
from object_format import bounds,opaque_rect

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('catalogues',nargs='+',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args()
    keys=set()
    for path in a.catalogues:
        for key,info in records(path):
            if info['kind']!=0:continue
            for tile,attr in struct.iter_unpack('<2H',key[12:]):
                code=(tile|((attr<<12)&0xf0000))&0x1ffff
                phases=range(8) if attr&8 else range(4) if attr&4 else [None]
                for phase in phases:
                    current=code if phase is None else (code&~(7 if attr&8 else 3))|phase
                    keys.add(current|((attr&3)<<17))
    section=json.loads((ROOT/'build/assets/MSLUG.json').read_text())['sections']['C4']
    with (ROOT/'build/assets/MSLUG.DAT').open('rb') as f:f.seek(section['offset']);c4=np.frombuffer(f.read(section['bytes']),dtype='uint8').reshape(-1,16,8)
    data_at=(4096+len(keys)*16+4095)&~4095;index=[];payload=[];nonempty=0
    for key in sorted(keys):
        packed=c4[key&0x1ffff];tile=np.empty((16,16),dtype='uint8');tile[:,::2]=packed&15;tile[:,1::2]=packed>>4
        if key&(1<<17):tile=tile[:,::-1]
        if key&(2<<17):tile=tile[::-1]
        active=bool(np.any(tile));nonempty+=active
        variants=np.where(tile[None,:,:],tile[None,:,:]+np.arange(16,dtype='uint16')[:,None,None]*16,0).astype('uint8')
        ys,xs=np.nonzero(tile);box=bounds(int(xs.min()),int(ys.min()),int(xs.max()-xs.min()+1),int(ys.max()-ys.min()+1)) if active else 0
        index.append((key|(int(active)<<31),data_at+4096*len(payload),box,opaque_rect(tile.tobytes(),16,16)));payload.append(variants.tobytes())
    out=bytearray(data_at);struct.pack_into('<8s6I',out,0,b'MSBGTIL2',2,4096,len(keys),4096,data_at,data_at+4096*len(keys))
    for n,item in enumerate(index):struct.pack_into('<4I',out,4096+n*16,*item)
    for data in payload:out.extend(data)
    a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_bytes(out)
    report={'development_intermediate':True,'release_ready':False,'quality':'native P8; HQ conversion required',
            'tile_banks':len(keys),'nonempty_banks':nonempty,'palette_variants':16,'bank_bytes':4096,
            'DMA_bytes':512,'layout':'row_major','resident_metadata_bytes':len(keys)*16,'bytes':len(out),
            'sha256':hashlib.sha256(out).hexdigest(),
            'scope':'Ready source tiles for persistent background planes; positions, viewport, palette colours and scroll are excluded from source identity.'}
    a.output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
