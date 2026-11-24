"""Verify every source pen recipe survives P8 packing, without writing a game package."""
import argparse
import struct
import zlib
from pathlib import Path

import numpy as np
from hq_columns import compile_columns
from hq_materials import Materials
from pack_hq_canvas import BANK, INFO_BYTES, SETS, banks, read_catalog


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('catalog',type=Path)
    parser.add_argument('native_dat',type=Path)
    args=parser.parse_args()
    raw=read_catalog(args.catalog)
    with args.native_dat.open('rb') as f:
        f.seek(64+4*32)
        name,at,n,crc,_=struct.unpack('<16s4I',f.read(32))
        f.seek(at)
        zoom=f.read(n)
    assert name.rstrip(b'\0')==b'ZOOM' and len(zoom)==65536 and zlib.crc32(zoom)==crc
    materials=Materials()
    shapes,strip_bytes,columns,parts=compile_columns(raw,zoom,args.catalog.parent.parent,materials)
    assert len(shapes)==24*columns+16*parts and len(strip_bytes)%BANK==0
    info=bytearray(INFO_BYTES)
    books=bytearray(8*INFO_BYTES)
    atlas=iter(banks(raw,info,materials,books))
    first=0
    for si,(_,count,width,height,_) in enumerate(SETS):
        directory,=struct.unpack_from('<I',raw,64+si*32+12)
        size=width*height
        for cell in range(count):
            index=first+cell
            slot=cell%(BANK//size)
            if slot==0:
                page=next(atlas)
            offset,=struct.unpack_from('<I',raw,directory+4*cell)
            reference=bytes(2*size)
            if offset:
                n,unpacked=struct.unpack_from('<HH',raw,offset)
                reference=zlib.decompress(raw[offset+4:offset+4+n])
                assert len(reference)==unpacked==2*size
            flags=info[index//2]>>((index%2)*4)&15
            if not flags:
                assert not any(reference)
                continue
            token,=struct.unpack_from('<I',books,4*index)
            resident=bool(token>>31)
            data=materials.hot if resident else materials.cold
            start=token&0x7fffffff
            end=start+struct.unpack_from('<H',data,start)[0]
            target=np.frombuffer(page,dtype='u1',count=size,offset=slot*size).reshape(height,width)
            restored=np.empty((height,width),dtype='<u2')
            pos=start+2
            top=0
            while pos<end:
                bottom,n=struct.unpack_from('<HH',data,pos)
                assert top<bottom<=height and 0<n<=256
                if resident:
                    ref,=struct.unpack_from('<I',data,pos+4)
                    recipes=np.frombuffer(materials.cold,dtype='<u2',count=n,offset=ref+2)
                    pos+=8
                else:
                    recipes=np.frombuffer(data,dtype='<u2',count=n,offset=pos+4)
                    pos+=4+2*n
                restored[top:bottom]=recipes[target[top:bottom]]
                del recipes  # banks() can extend the bytearray on its next page.
                top=bottom
            assert top==height and pos==end and restored.tobytes()==reference,(si,cell)
            assert bool(flags&4)==bool(np.all(((restored&15)==15)|(((restored>>8)&15)==15)))
        first+=count
    assert next(atlas,None) is None
    print(f'{first} cells round-tripped, {columns} object columns, {parts} strips')


if __name__=='__main__':
    main()
