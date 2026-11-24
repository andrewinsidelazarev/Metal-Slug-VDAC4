"""Pack complete object sources with fully resident binary metadata."""
import argparse, hashlib, json, struct, zlib
from pathlib import Path
from object_format import bounds,opaque_rect

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('source',type=Path);p.add_argument('output',type=Path);a=p.parse_args()
    raw=a.source.read_bytes();h=struct.unpack_from('<8s6I',raw)
    if h[0]!=b'MSOBJGP1' or h[1:3]!=(1,4096):raise ValueError('Native object source format')
    metadata=raw[h[4]:h[4]+h[5]]
    if zlib.crc32(metadata)!=h[6]:raise ValueError('Native object metadata CRC')
    m=json.loads(metadata);entries=[];parts=[];keys=set()
    for r in m['resources']:
        key=struct.unpack('<4I',bytes.fromhex(r['dma_key']))
        if key in keys:raise ValueError('Object key prefix collision')
        keys.add(key);first=len(parts);merged={}
        for phase,items in enumerate(r['phases']):
            for part in items:
                shape=tuple(part[k] for k in ('leaf','x','y','width','height','palette_group'))
                merged[shape]=merged.get(shape,0)|(255 if len(r['phases'])==1 else 1<<phase)
        for (leaf,x,y,w,hh,palette),mask in merged.items():
            l=m['leaves'][leaf];parts.append((l['offset'],x,y,w,hh,l['bytes'],palette,mask))
        entries.append((*key,first,len(parts)-first,r['width'],r['height']))
    object_parts=len(parts);fonts=[]
    for font in m['fonts']:
        fonts.append(len(parts))
        if len(font['atlases'])!=64 or font['glyphs']!=4096:raise ValueError('Incomplete font set')
        for leaf in font['atlases']:
            l=m['leaves'][leaf];parts.append((l['offset'],0,0,8,512,l['bytes'],0,255))
    if len(parts)>65535:raise ValueError('Object part ID limit')
    entries.sort();index=b''.join(struct.pack('<4I4H',*r) for r in entries)
    index_at=4096;parts_at=(index_at+len(index)+4095)&~4095;data_at=(parts_at+16*len(parts)+4095)&~4095
    shift=data_at-4096
    part_data=b''.join(struct.pack('<3IH2B',at+shift,bounds(x,y,w,hh),opaque_rect(raw[at:at+w*hh],w,hh),n,pal,mask)
                       for at,x,y,w,hh,n,pal,mask in parts)
    header=bytearray(4096);length=data_at+h[4]-4096
    values=(2,4096,len(entries),len(parts),index_at,parts_at,data_at,length,zlib.crc32(index),zlib.crc32(part_data),
            fonts[0],fonts[1],object_parts,64,1)
    font_mask=b''.join(bytes.fromhex(f['empty_mask']) for f in m['fonts'])
    if len(font_mask)!=1024:raise ValueError('Font empty mask')
    struct.pack_into('<8s19I',header,0,b'MSOBJDM2',*values,1,128,1024,zlib.crc32(font_mask))
    struct.pack_into('<I',header,21*4,2)
    struct.pack_into('<5I',header,24*4,m['fonts'][0]['variant_offset']+shift,m['fonts'][1]['variant_offset']+shift,8,8,16)
    header[128:1152]=font_mask
    out=bytearray(header);out.extend(index);out.extend(bytes(parts_at-len(out)));out.extend(part_data)
    out.extend(bytes(data_at-len(out)));out.extend(raw[4096:h[4]])
    if len(out)!=length:raise ValueError('Object DMA pack length')
    a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_bytes(out)
    report={'development_intermediate':True,'release_ready':False,'quality':'native P8; HQ stage and new logical runtime integration outstanding',
            'resources':len(entries),'parts':len(parts),'object_parts':object_parts,'font_atlases':128,
            'resident_metadata_bytes':len(index)+len(part_data),'runtime_metadata_reads':0,
            'payload_alignment':4096,'DMA_length_alignment':512,'bytes':len(out),
            'source_sha256':hashlib.sha256(raw).hexdigest(),'sha256':hashlib.sha256(out).hexdigest()}
    a.output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
