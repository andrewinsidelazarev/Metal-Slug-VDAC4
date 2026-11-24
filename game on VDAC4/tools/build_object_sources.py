"""Compile complete native background/sprite/panel sources for direct RAM_G DMA.

This is the native-index intermediate for the logical renderer. It preserves
live palettes and includes all auto-animation phases. It is not the HQ release
pack and is intentionally kept outside build/assets/MSLUG.DAT and dist/.
"""
import argparse, hashlib, json, struct, zlib
from pathlib import Path
import numpy as np
from prepare_roms import ROOT
from object_format import source_bands

def records(path):
    raw=path.read_bytes()
    if raw[:8]!=b'MSOBJC01':raise ValueError('Object source catalogue header')
    at=8
    while at<len(raw):
        size=struct.unpack_from('<I',raw,at)[0];at+=4;end=at+size
        if size<32 or end>len(raw):raise ValueError('Object source extent')
        frame,writer,owner,key_bytes,pals=struct.unpack_from('<5I',raw,at)
        key=raw[at+20:at+20+key_bytes];kind,columns,rows=struct.unpack_from('<3I',key)
        if kind>2 or not columns or not 1<=rows<=32 or key_bytes!=12+columns*rows*4 or size!=20+key_bytes+pals*34:
            raise ValueError('Incomplete or unclassified logical source')
        bindings=struct.unpack_from('<%dH'%pals,raw,at+20+key_bytes)
        colors=np.frombuffer(raw,dtype='<u2',count=pals*16,offset=at+20+key_bytes+pals*2).reshape(pals,16).copy()
        yield key,{'frame':frame,'writer':writer,'context':owner,'kind':kind,'columns':columns,'rows':rows,
                   'bindings':bindings,'colors':colors}
        at=end

def assemble(key,info,c4,phase):
    columns,rows=info['columns'],info['rows'];width,height=columns*16,rows*16
    words=np.frombuffer(key,dtype='<u2',offset=12).reshape(columns,rows,2)
    slots=words[:,:,1]>>8;groups=int(slots.max())//16+1
    planes=[np.zeros((height,width),dtype='uint8') for _ in range(groups)]
    for x in range(columns):
        for y in range(rows):
            tile,attr=map(int,words[x,y]);code=(tile|((attr<<12)&0xf0000))&0x1ffff
            if attr&8:code=(code&~7)|(phase&7)
            elif attr&4:code=(code&~3)|(phase&3)
            data=c4[code]
            if attr&1:data=data[:,::-1]
            if attr&2:data=data[::-1,:]
            slot=attr>>8;indices=np.where(data,(slot%16)*16+data,0).astype('uint8')
            planes[slot//16][y*16:y*16+16,x*16:x*16+16]=indices
    return planes

def compile_sources(inputs,out):
    selected={};sources=[]
    for path in inputs:
        sources.append({'path':str(path),'sha256':hashlib.sha256(path.read_bytes()).hexdigest()})
        for key,info in records(path):
            # Native index graphics are colour-independent. The best captured
            # colour anchor is retained for the subsequent R-Type HQ stage.
            colors=info['colors'];score=len(np.unique(colors))*(1<<24)+int(colors.astype('uint64').sum())
            if key not in selected or score>selected[key][0]:selected[key]=(score,info)
    manifest=json.loads((ROOT/'build/assets/MSLUG.json').read_text());sections=manifest['sections']
    with (ROOT/'build/assets/MSLUG.DAT').open('rb') as f:
        def section(name):s=sections[name];f.seek(s['offset']);return f.read(s['bytes'])
        packed=np.frombuffer(section('C4'),dtype='uint8').reshape(-1,16,8)
        c4=np.empty((len(packed),16,16),dtype='uint8');c4[:,:,::2]=packed&15;c4[:,:,1::2]=packed>>4
        nonempty=np.any(c4,axis=(1,2))
        fonts=[section('FIXC'),section('FIXB')]
    out.parent.mkdir(parents=True,exist_ok=True);resources=[];payloads={};leaves=[]
    with out.open('wb') as f:
        f.write(bytes(4096))
        def store(data):
            sha=hashlib.sha256(data).hexdigest()
            if sha in payloads:return payloads[sha]
            f.write(bytes(-f.tell()%4096));at=f.tell();f.write(data);f.write(bytes(-len(data)%512))
            leaf={'offset':at,'bytes':(len(data)+511)&~511,'content_bytes':len(data),'crc32':zlib.crc32(data),'sha256':sha}
            payloads[sha]=len(leaves);leaves.append(leaf);return payloads[sha]
        for key,(_,info) in sorted(selected.items()):
            phases=[];words=np.frombuffer(key,dtype='<u2',offset=12).reshape(-1,2)
            codes=[(int(t)|((int(a)<<12)&0xf0000))&0x1ffff for t,a in words]
            sort_tile=min((code for code in codes if nonempty[code]),default=0)
            animated=bool(np.any(words[:,1]&12))
            for phase in range(8 if animated else 1):
                parts=[]
                for group,plane in enumerate(assemble(key,info,c4,phase)):
                    ys,xs=np.nonzero(plane)
                    if not len(xs):continue
                    for left,top,stride,height in source_bands(plane):
                        max_rows=65024//stride
                        if not max_rows:raise ValueError('Object source too wide')
                        for y in range(top,top+height,max_rows):
                            end=min(y+max_rows,top+height);data=plane[y:end,left:left+stride].tobytes()
                            leaf=store(data);parts.append({'leaf':leaf,'x':left,'y':y,'width':stride,'height':end-y,'palette_group':group})
                phases.append(parts)
            resources.append({'id':hashlib.sha256(key).hexdigest(),'kind':info['kind'],'width':info['columns']*16,'height':info['rows']*16,
                              'sort_tile':sort_tile,
                              'dma_key':hashlib.md5(key).hexdigest(),
                              'palette_slots':len(info['bindings']),'phases':phases,
                              'HQ_palette_anchor':info['colors'].tolist()})
        font_entries=[]
        for kind,data in zip(('FIXC','FIXB'),fonts):
            # Every 64-glyph atlas is exactly 4 KiB; native glyph ID resolves
            # directly to an atlas and CELL, without catalogue I/O per glyph.
            mask=np.packbits(np.all(np.frombuffer(data,dtype='uint8').reshape(4096,64)==0,axis=1),bitorder='little').tobytes()
            atlases=[store(data[i:i+4096]) for i in range(0,len(data),4096)]
            f.write(bytes(-f.tell()%4096));variant_at=f.tell()
            native=np.frombuffer(data,dtype='uint8').reshape(4096,1,64)
            variants=np.where(native,native+(np.arange(16,dtype='uint16')[None,:,None]*16),0).astype('uint8')
            f.write(variants.tobytes())
            font_entries.append({'kind':kind,'glyphs':4096,'empty_mask':mask.hex(),'variant_offset':variant_at,
                                 'variant_bytes':variants.size,'atlases':atlases})
        f.write(bytes(-f.tell()%4096));metadata_at=f.tell()
        metadata={'resources':resources,'leaves':leaves,'fonts':font_entries}
        raw=json.dumps(metadata,separators=(',',':')).encode();f.write(raw);f.write(bytes(-len(raw)%4096))
        h=bytearray(4096);struct.pack_into('<8s6I',h,0,b'MSOBJGP1',1,4096,len(resources),metadata_at,len(raw),zlib.crc32(raw))
        f.seek(0);f.write(h)
    report={'development_intermediate':True,'release_ready':False,'quality':'native P8 source indices; HQ conversion/integration still required',
            'sources':sources,'logical_resources':len(resources),'resident_font_glyphs':8192,'unique_payloads':len(leaves),
            'parts':sum(len(p) for r in resources for p in r['phases']), 'bytes':out.stat().st_size,
            'sha256':hashlib.sha256(out.read_bytes()).hexdigest(),'payload_alignment':4096,'DMA_length_alignment':512,
            'largest_DMA_payload':max(l['bytes'] for l in leaves),'raw_metadata_bytes':len(raw),
            'objects_by_kind':{name:sum(r['kind']==k for r in resources) for k,name in enumerate(('backgrounds','sprites','panels'))}}
    out.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('inputs',nargs='+',type=Path);p.add_argument('--output',type=Path,required=True);a=p.parse_args();compile_sources(a.inputs,a.output)

if __name__=='__main__':main()
