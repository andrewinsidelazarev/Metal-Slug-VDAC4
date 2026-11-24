"""Add a scene-clustered P8 sprite atlas while retaining all original sprite addresses."""
import hashlib
import json
import shutil
import struct
import tempfile
import zlib
from pathlib import Path

BANK=32768
CELL=32*35
PER=BANK//CELL
SPRITES=131072
FLAGS=(SPRITES+2*4096)//2
MAGIC=b'MSTILE01'


def texture_index(assign):
    pages=bytearray()
    directory=bytearray(1024)
    slots=bytearray()
    ordinal=0
    for page in range(512):
        keys=[n for n in range(page*256,page*256+256) if n in assign]
        if not keys:continue
        struct.pack_into('<H',directory,page*2,len(pages)//48+1)
        masks=[0]*8
        for n in keys:masks[(n%256)//32]|=1<<(n%32)
        bases=[]
        for mask in masks:
            bases.append(ordinal)
            ordinal+=mask.bit_count()
        pages.extend(struct.pack('<8I8H',*masks,*bases))
        for n in keys:slots.extend(struct.pack('<H',assign[n]))
    assert ordinal==len(assign)
    return directory+pages+slots,len(pages)//48


def pack(source,target,groups):
    source,target=Path(source),Path(target)
    if source.resolve()==target.resolve():raise ValueError("distinct input and output required")
    with source.open('rb') as inp:
        header=bytearray(inp.read(2048))
        tag,_,directory,textures,_,columns,parts,strips,hot=struct.unpack_from('<8s8I',header,24)
        if tag!=b'MSHQ640B':raise ValueError("native HQ layout required")
        checksum,=struct.unpack_from('<I',header,20)
        struct.pack_into('<I',header,20,0)
        if zlib.crc32(header)!=checksum:raise ValueError("DAT header CRC")
        foot=directory+FLAGS
        inp.seek(foot)
        _,_,colors,variants,_=struct.unpack('<5I',inp.read(20))
        inp.seek(foot+28)
        if any(inp.read(32)):raise ValueError("occupied HQ extension")
        meta_size=(SPRITES+8192)*4+24*columns+16*parts+64*colors+12*variants+hot
        banks=(SPRITES+PER-1)//PER+2*((4096+112)//113)
        palettes=textures+BANK*(banks+(meta_size+BANK-1)//BANK)+strips
        assert palettes% BANK==0 and 0<len(groups)<=65535//PER
        assign={}
        for i,g in enumerate(groups):
            if not 0<len(g)<=PER:raise ValueError("sprite bank capacity")
            for slot,k in enumerate(g):
                if k in assign or not 0<=k<SPRITES:raise ValueError("sprite map")
                assign[k]=PER*i+slot
        index,page_count=texture_index(assign)
        index_extent=(len(index)+BANK-1)//BANK*BANK
        image_at=palettes+index_extent
        extra=index_extent+len(groups)*BANK
        struct.pack_into('<I',header,56,strips+extra)
        struct.pack_into('<I',header,20,zlib.crc32(header))
        with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as temp:
            tmp=Path(temp.name)
        try:
            with tmp.open('wb+') as out:
                out.write(header)
                inp.seek(2048)
                remaining=palettes-2048
                while remaining:
                    data=inp.read(min(remaining,1<<20))
                    if not data:raise ValueError("truncated texture catalogue")
                    out.write(data);remaining-=len(data)
                out.write(index);out.write(bytes(index_extent-len(index)))
                for group in groups:
                    bank=bytearray(BANK)
                    for slot,k in enumerate(group):
                        inp.seek(textures+(k//PER)*BANK+(k%PER)*CELL)
                        cell=inp.read(CELL)
                        if len(cell)!=CELL:raise ValueError("truncated sprite")
                        bank[slot*CELL:(slot+1)*CELL]=cell
                    out.write(bank)
                inp.seek(palettes);shutil.copyfileobj(inp,out,1<<20)
                out.seek(foot+28)
                out.write(struct.pack('<8s6I',MAGIC,palettes,len(index),zlib.crc32(index),
                                      page_count,len(assign),len(groups)))
            tmp.replace(target)
        finally:tmp.unlink(missing_ok=True)
    return dict(tiles=len(assign),banks=len(groups),index_bytes=len(index),index_at=palettes,
                texture_at=image_at,extra_bytes=extra,index_sha256=hashlib.sha256(index).hexdigest())


if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser(description=__doc__)
    for arg in ('source','plan','output'):parser.add_argument(arg,type=Path)
    args=parser.parse_args()
    print(pack(args.source,args.output,json.loads(args.plan.read_text())['banks']))
