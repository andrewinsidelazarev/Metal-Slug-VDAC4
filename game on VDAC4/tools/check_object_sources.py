"""Verify complete prepared object images against independent ROM addressing."""
import argparse, hashlib, json, struct, zlib
from pathlib import Path
import numpy as np
from prepare_roms import ROOT
from build_object_sources import records
from object_format import parts as decode_parts,unpack_bounds

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('pack',type=Path);p.add_argument('catalogues',nargs='+',type=Path);a=p.parse_args()
    raw=a.pack.read_bytes();h=struct.unpack_from('<32I',raw)
    if raw[:8] not in (b'MSOBJDM2',b'MSOBJDM3',b'MSOBJDM4') or h[9]!=len(raw):raise ValueError('Object DMA header')
    banked=raw[:8]!=b'MSOBJDM2'
    index=raw[h[6]:h[6]+h[4]*24];part_data=raw[h[7]:h[7]+h[5]*16]
    assert zlib.crc32(index)==h[10] and zlib.crc32(part_data)==h[11]
    entries={tuple(r[:4]):r[4:] for r in struct.iter_unpack('<4I4H',index)}
    parts=decode_parts(raw,h);catalogue={}
    for path in a.catalogues:
        for key,info in records(path):catalogue[key]=info
    assert len(catalogue)==len(entries)==h[4]
    sections=json.loads((ROOT/'build/assets/MSLUG.json').read_text())['sections']
    with (ROOT/'build/assets/MSLUG.DAT').open('rb') as f:
        def section(name):s=sections[name];f.seek(s['offset']);return f.read(s['bytes'])
        c4=np.frombuffer(section('C4'),dtype='uint8');fonts=[section('FIXC'),section('FIXB')]
    cases=texels=0;seen=set()
    for key,info in catalogue.items():
        identity=struct.unpack('<4I',hashlib.md5(key).digest());first,count,width,height=entries[identity]
        assert width==info['columns']*16 and height==info['rows']*16
        descriptors=np.frombuffer(key,dtype='<u2',offset=12).reshape(info['columns'],info['rows'],2)
        yy,xx=np.indices((height,width),dtype='uint32');word=descriptors[xx//16,yy//16]
        attr=word[:,:,1].astype('uint32');base=(word[:,:,0].astype('uint32')|((attr<<12)&0xf0000))&0x1ffff
        sx=np.where(attr&1,15-(xx&15),xx&15);sy=np.where(attr&2,15-(yy&15),yy&15)
        phases=8 if np.any(attr&12) else 1
        for phase in range(phases):
            tile=np.where(attr&8,(base&0xfffffff8)|(phase&7),np.where(attr&4,(base&0xfffffffc)|(phase&3),base))
            packed=c4[tile*128+sy*8+sx//2];pen=(packed>>((sx&1)*4))&15
            expected=np.where(pen,((attr>>8)<<4)|pen,0).astype('uint16')
            actual=np.zeros((height,width),dtype='uint16')
            for offset,x,y,w,hh,n,palette,mask,opaque in parts[first:first+count]:
                if not mask&(1<<phase):continue
                assert offset%(512 if banked else 4096)==n%512==0 and 0<n<=65024 and offset>=h[8] and offset+n<=len(raw)
                if banked:assert n<=32768-offset%32768
                assert x+w<=width and y+hh<=height
                image=np.frombuffer(raw,dtype='uint8',count=w*hh,offset=offset).reshape(hh,w).astype('uint16')
                if opaque&(1<<30):
                    ox,oy,ow,oh=unpack_bounds(opaque)
                    assert ox+ow<=w and oy+oh<=hh and np.all(image[oy:oy+oh,ox:ox+ow]!=0)
                assert not any(raw[offset+w*hh:offset+n])
                image=np.where(image,image+palette*256,0)
                target=actual[y:y+hh,x:x+w];assert not np.any((image!=0)&(target!=0));target|=image
                seen.add((offset,n));texels+=w*hh
            if not np.array_equal(actual,expected):raise ValueError('Object source differs: '+hashlib.sha256(key).hexdigest())
            cases+=1
    for bank,font in enumerate(fonts):
        empty=np.packbits(np.all(np.frombuffer(font,dtype='uint8').reshape(4096,64)==0,axis=1),bitorder='little').tobytes()
        assert raw[128+bank*512:128+(bank+1)*512]==empty
        prepared=np.frombuffer(raw,dtype='uint8',count=4194304,offset=h[24+bank]).reshape(4096,16,64)
        original=np.frombuffer(font,dtype='uint8').reshape(4096,1,64)
        expected=np.where(original,original+(np.arange(16,dtype='uint16')[None,:,None]*16),0).astype('uint8')
        assert np.array_equal(prepared,expected)
        for atlas in range(64):
            offset,x,y,w,hh,n,palette,mask,opaque=parts[h[12+bank]+atlas]
            assert (x,y,w,hh,n,palette,mask)==(0,0,8,512,4096,0,255)
            assert raw[offset:offset+4096]==font[atlas*4096:(atlas+1)*4096]
    report={'passed':True,'whole_object_phases':cases,'logical_sources':len(catalogue),'prepared_source_texels':texels,
            'font_glyphs':8192,'different_source_indices':0,'checked_DMA_ranges':len(seen),
            'pack_sha256':hashlib.sha256(raw).hexdigest(),'scope':'Complete unclipped native object/background sources and all automatic animation phases versus direct packed-ROM addressing; all glyph atlases exact. No target timing or HQ claim.'}
    a.pack.with_suffix('.check.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
