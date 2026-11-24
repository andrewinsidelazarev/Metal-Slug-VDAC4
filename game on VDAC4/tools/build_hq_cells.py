"""Build every ROM cell offline using the R-Type VDAC2 HQ/pen-preserving path.

The runtime receives two indexed pen/alpha planes, not reference RGB colors.
Live Neo Geo palettes therefore remain live, including fades and flashes.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import sqlite3
import struct
import sys
import threading
import zlib
import numpy as np
from PIL import Image
from hq_scaler import expand,helper,ARCHIVE_SHA256
from prepare_roms import ROOT
from hq_inputs import cell_inputs

REFERENCE=Path('E:/zx/R-Type VDAC2/Source/Tools')
sys.path.insert(0,str(REFERENCE))
from m72_ft812_compositor import encode_cell
sys.path.pop(0)
maps_lock=threading.Lock()
maps={}


def mix_map(colors):
    digest=hashlib.sha256(colors.tobytes()).hexdigest()
    with maps_lock:
        if digest in maps:return maps[digest]
        path=ROOT/f'build/hq-catalog/maps/{digest}.npz';path.parent.mkdir(parents=True,exist_ok=True)
        if path.exists():
            d=np.load(path);result=(d['a'],d['b'],d['w'])
        else:
            source=((colors[:,:3].astype('int16')*15+127)//255)
            a,b,w=np.indices((16,16,16)).reshape(3,-1)
            candidates=(source[a]*(15-w[:,None])+source[b]*w[:,None]+7)//15
            values=np.arange(4096);targets=np.stack((values>>8,(values>>4)&15,values&15),axis=1)
            best=np.empty(4096,dtype='int32')
            for first in range(0,4096,128):
                delta=targets[first:first+128,None,:]-candidates[None,:,:]
                best[first:first+128]=np.argmin(np.sum(delta*delta,axis=2),axis=1)
            result=(a[best].astype('uint8'),b[best].astype('uint8'),w[best].astype('uint8'))
            np.savez_compressed(path,a=result[0],b=result[1],w=result[2])
        maps[digest]=result;return result


def convert_batch(batch):
    # All members of a batch share the reference palette and native geometry.
    colors,source_size,target,entries=batch
    width,height=source_size;tw,th=target;pad=4;stepw=width+8;steph=height+8;columns=16
    sheet=np.zeros((((len(entries)+columns-1)//columns)*steph,columns*stepw,4),dtype='uint8')
    sources=[]
    for i,entry in enumerate(entries):
        packed=np.frombuffer(entry['raw'],dtype='uint8')
        if width==16:
            pens=np.empty(width*height,dtype='uint8');pens[0::2]=packed&15;pens[1::2]=packed>>4;pens=pens.reshape(height,width)
        else:pens=packed.reshape(height,width)
        sources.append(pens);rgba=colors[pens].copy();rgba[pens==0,3]=0
        x=i%columns*stepw+pad;y=i//columns*steph+pad;sheet[y:y+height,x:x+width]=rgba
    expanded=expand(Image.fromarray(sheet),6)
    a,b,w=mix_map(colors);rgb444=((colors[:,:3].astype('int16')*15+127)//255)
    result=[]
    for i,(entry,pens) in enumerate(zip(entries,sources)):
        x=(i%columns*stepw+pad)*6;y=(i//columns*steph+pad)*6
        rgba=np.asarray(expanded.crop((x,y,x+width*6,y+height*6)).resize(target,Image.Resampling.LANCZOS),dtype='uint16')
        q=(rgba*15+127)//255
        cell=((q[:,:,3]<<12)|(q[:,:,0]<<8)|(q[:,:,1]<<4)|q[:,:,2]).astype('uint16')
        first,second=encode_cell(cell,a,b,w,False,pens,rgb444,True)
        first=np.where((first&15)!=0,first,0)
        if second is None:second=np.zeros_like(first)
        else:second=np.where((second&15)!=0,second,0)
        paired=(first.astype('<u2')|(second.astype('<u2')<<8)).astype('<u2').tobytes()
        packed=zlib.compress(paired,9)
        result.append((entry['key'],struct.pack('<HH',len(packed),len(paired))+packed))
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs',type=int,default=4);parser.add_argument('--max-cells',type=int)
    args=parser.parse_args();helper()
    folder=ROOT/'build/hq-catalog';folder.mkdir(exist_ok=True)
    manifest=json.loads((ROOT/'build/assets/MSLUG.json').read_text());raw=(ROOT/'build/assets/MSLUG.DAT').read_bytes()
    sprite_anchors=np.fromfile(folder/'sprites.anchors',dtype='<u4').reshape(-1,17)
    font_anchors=np.fromfile(folder/'fonts.anchors',dtype='<u4').reshape(-1,17)
    sets=[('C4',16,16,(32,35),sprite_anchors),('FIXC',8,8,(16,18),font_anchors[:4096]),('FIXB',8,8,(16,18),font_anchors[4096:])]
    canonical=np.array([0]+[0xff000000|((p*71%224+31)<<16)|((p*149%224+31)<<8)|(p*197%224+31) for p in range(1,16)],dtype='<u4')
    entries={};groups={};directories={};stats={};selected=0
    for name,width,height,target,anchors in sets:
        section=manifest['sections'][name];data=raw[section['offset']:section['offset']+section['bytes']]
        stride=width*height//(2 if width==16 else 1);count=len(data)//stride;directories[name]=[None]*count
        known={}
        for code,row in enumerate(anchors):
            if row[0]:
                body=data[code*stride:(code+1)*stride]
                if body not in known or row[0]>known[body][0]:known[body]=row
        used=blank=real=0
        for code in range(count):
            body=data[code*stride:(code+1)*stride]
            if not any(body):blank+=1;directories[name][code]=b'';continue
            if args.max_cells is not None and selected>=args.max_cells:continue
            row=anchors[code] if anchors[code,0] else known.get(body)
            palette=row[1:].astype('<u4') if row is not None else canonical
            real+=row is not None
            colors=np.stack(((palette>>16)&255,(palette>>8)&255,palette&255,palette>>24),axis=1).astype('uint8');colors[0]=0
            key=hashlib.sha256(b'MSLUGHQ-CELL-v1'+bytes((width,height,*target))+body+colors.tobytes()).digest()
            directories[name][code]=key
            if key not in entries:
                entry={'key':key,'raw':body};entries[key]=entry
                group=(colors.tobytes(),width,height,*target)
                groups.setdefault(group,[]).append(entry);selected+=1
            used+=1
        stats[name]={'count':count,'blank':blank,'selected':used,'real_palette_anchor':int(real),'canonical_anchor':used-int(real),'cell_size':list(target)}
        print(name,stats[name],flush=True)
    db=sqlite3.connect(folder/'cells.sqlite');db.execute('CREATE TABLE IF NOT EXISTS cell (key BLOB PRIMARY KEY,data BLOB NOT NULL)')
    records={};tasks=[];cached=0
    for group,items in sorted(groups.items()):
        missing=[]
        for entry in items:
            row=db.execute('SELECT data FROM cell WHERE key=?',(entry['key'],)).fetchone()
            if row:records[entry['key']]=row[0];cached+=1
            else:missing.append(entry)
        colors=np.frombuffer(group[0],dtype='uint8').reshape(16,4)
        for first in range(0,len(missing),256):tasks.append((colors,group[1:3],group[3:5],missing[first:first+256]))
    print(f'Unique cells {len(entries)}, cached {cached}, conversion batches {len(tasks)}',flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for i,result in enumerate(pool.map(convert_batch,tasks)):
            for key,record in result:records[key]=record;db.execute('INSERT OR REPLACE INTO cell VALUES (?,?)',(key,record))
            db.commit();print(f'HQ batch {i+1}/{len(tasks)}, ready {len(records)}/{len(entries)}',flush=True)
    output=ROOT/('build/assets/MSLUGHQ-SAMPLE.DAT' if args.max_cells is not None else 'build/assets/MSLUGHQ.DAT')
    header=bytearray(2048);struct.pack_into('<8sIIIIII',header,0,b'MSHQCEL1',1,2048,3,int(args.max_cells is None),0,0)
    directory_at=2048
    for i,(name,width,height,target,anchors) in enumerate(sets):
        struct.pack_into('<8sIIIIII',header,64+i*32,name.encode(),len(directories[name]),directory_at,*target,width,height)
        directory_at+=len(directories[name])*4
    temporary=output.with_suffix('.tmp');offsets={}
    with temporary.open('wb') as file:
        file.write(header);file.write(bytes(directory_at-2048))
        # ROM tile order preserves spatial locality: adjacent sprite/font cells
        # must not become random SD seeks just because their hashes differ.
        ordered=dict.fromkeys(key for directory in directories.values() for key in directory if key)
        for key in ordered:
            record=records[key]
            offsets[key]=file.tell();file.write(record);file.write(bytes(-len(record)%4))
        length=file.tell();file.seek(2048)
        for name,*_ in sets:
            for key in directories[name]:file.write(struct.pack('<I',offsets[key] if key else 0))
        struct.pack_into('<I',header,28,length);struct.pack_into('<I',header,24,zlib.crc32(header));file.seek(0);file.write(header)
    temporary.replace(output)
    report={'complete':args.max_cells is None,'format':'MSHQCEL1','offline':'xBRZ 1.9 x6 -> Lanczos; R-Type VDAC2 encode_cell with source-pen constraints',
            'logical_frame':[640,480],'record_order':'first occurrence in ROM tile directories','reference_archive_sha256':ARCHIVE_SHA256,'sets':stats,'unique_cells':len(records),
            'bytes':length,'sha256':hashlib.sha256(output.read_bytes()).hexdigest(),'input_sha256':cell_inputs()}
    output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report),flush=True)


if __name__=='__main__':main()
