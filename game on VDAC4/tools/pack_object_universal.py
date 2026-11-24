"""Add complete offline P8 ROM banks for uncaptured native source combinations."""
import argparse,hashlib,json,struct,zlib
from pathlib import Path
import numpy as np
from prepare_roms import ROOT

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('input',type=Path);p.add_argument('output',type=Path);a=p.parse_args()
    raw=a.input.read_bytes();h=list(struct.unpack_from('<32I',raw));assert raw[:8]==b'MSOBJDM3' and h[2]==3 and len(raw)==h[9]
    manifest=json.loads((ROOT/'build/assets/MSLUG.json').read_text());section=manifest['sections']['C4']
    with (ROOT/'build/assets/MSLUG.DAT').open('rb') as f:f.seek(section['offset']);packed=f.read(section['bytes'])
    c=np.frombuffer(packed,dtype='uint8').reshape(131072,16,8);tiles=np.empty((131072,16,16),dtype='uint8');tiles[:,:,::2]=c&15;tiles[:,:,1::2]=c>>4
    used=np.any(tiles,axis=(1,2));mask=np.packbits(used,bitorder='little').tobytes();metadata_at=len(raw);assert not metadata_at%32768
    mapping=np.full(4096,0xffffffff,dtype='<u4');bank_count=0
    a.output.parent.mkdir(parents=True,exist_ok=True)
    with a.output.open('w+b') as out:
        out.write(raw);out.write(bytes(32768))
        for bank in range(1024):
            if not np.any(used[bank*128:(bank+1)*128]):continue
            mapping[bank]=out.tell();out.write(tiles[bank*128:(bank+1)*128].tobytes());bank_count+=1
        length=out.tell();metadata=mapping.tobytes()+mask;assert len(metadata)==32768
        out.seek(metadata_at);out.write(metadata);header=bytearray(raw[:4096]);header[:8]=b'MSOBJDM4';h[2]=4;h[9]=length;h[29:32]=[metadata_at,32768,zlib.crc32(metadata)]
        struct.pack_into('<30I',header,8,*h[2:]);out.seek(0);out.write(header)
    # Independent packed-ROM addressing checks every prepared flip, not just
    # the previously captured animation sources.
    checks=0
    with a.output.open('rb') as out:
        yy,xx=np.indices((16,16));
        for bank,at in enumerate(mapping[:1024]):
            if at==0xffffffff:assert not np.any(used[bank*128:(bank+1)*128]);continue
            out.seek(int(at));actual=np.frombuffer(out.read(32768),dtype='uint8').reshape(128,16,16)
            codes=np.arange(bank*128,(bank+1)*128,dtype='uint32')[:,None,None]
            byte=np.frombuffer(packed,dtype='uint8')[codes*128+yy*8+xx//2]
            expected=(byte>>((xx&1)*4))&15;assert np.array_equal(actual,expected);checks+=128
    report={'development_intermediate':True,'release_ready':False,'format':'MSOBJDM4','quality':'native P8/4444, HQ still required',
        'complete_ROM_tiles':131072,'nonempty_tiles':int(used.sum()),'prepared_source_tiles_checked':checks,'reflection':'BL616/GPU matrix; no duplicate flipped textures','universal_banks':bank_count,
        'universal_resident_metadata_bytes':32768,'bytes':a.output.stat().st_size,'sha256':hashlib.sha256(a.output.read_bytes()).hexdigest(),
        'scope':'All native tile-map/animation combinations have ready DMA texture banks; no ESP texel decoding or ROM read during rendering'}
    a.output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
