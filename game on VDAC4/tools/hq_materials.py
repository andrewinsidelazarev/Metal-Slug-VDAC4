"""Lossless P8 rows. Each screen pixel samples one index and one ARGB8888 entry."""
import hashlib
import json
import struct
import numpy as np
from collections import defaultdict
from pathlib import Path


def group_palette_banks(body, cache, rows, page):
    """Place co-visible palettes in the same 32 KiB DMA bank."""
    plan_path = Path(__file__).resolve().parents[1]/'assets/graphics/hq-palette-banks.json'
    if not plan_path.is_file():
        return body, rows, 32768
    plan = json.loads(plan_path.read_text(encoding='ascii'))
    if hashlib.sha256(body).hexdigest() != plan['source_sha256']:
        return body, rows, 32768
    # Offsets in the saved plan refer to this exact ungrouped palette pool.
    # A changed catalogue uses the normal layout until its plan is regenerated.
    bank_bytes = 32768
    grouped = bytearray(len(body))
    payloads = {offset:data for data,offset in cache.items()}
    if page not in (16384,bank_bytes):
        raise ValueError('Unsupported palette DMA page')
    if any(len(data)>page for data in cache):
        page=bank_bytes
    used = [0]*(len(body)//page)
    offsets = {}
    spill = []
    def place(old, block):
        if old in offsets:
            raise ValueError('Duplicate palette bank entry')
        data = payloads[old]
        at = block*page+used[block]
        grouped[at:at+len(data)] = data
        offsets[old] = at
        used[block] += len(data)
    for bank, group in enumerate(plan['banks']):
        first = bank*(bank_bytes//page)
        blocks = range(first, first+bank_bytes//page)
        if any(old not in payloads for old in group) or blocks.stop>len(used):
            raise ValueError('Invalid palette bank entry')
        for old in group:
            block = next((k for k in blocks if used[k]+len(payloads[old])<=page), None)
            if block is None:
                spill.append(old)
            else:
                place(old, block)
    for old in sorted(spill,key=lambda k:-len(payloads[k])):
        block = max((k for k in range(len(used)) if used[k]+len(payloads[old])<=page),
                    key=used.__getitem__, default=None)
        if block is None:
            block = len(used)
            grouped.extend(bytes(bank_bytes))
            used.extend([0]*(bank_bytes//page))
        place(old, block)
    if len(offsets)!=len(payloads):
        raise ValueError('Incomplete palette bank layout')
    return grouped, [(token,pal,offsets[old]) for token,pal,old in rows], page


def indexed(pairs):
    pixels = np.asarray(pairs, dtype='<u2')
    height,width = pixels.shape
    indices = np.empty((height,width), dtype=np.uint8)
    bands = bytearray()
    start = 0
    while start<height:
        end = height
        values, inverse = np.unique(pixels[start:end], return_inverse=True)
        if len(values)>256:
            lo,hi = start+1,height
            while lo+1<hi:
                mid = (lo+hi)//2
                if len(np.unique(pixels[start:mid]))<=256:
                    lo = mid
                else:
                    hi = mid
            end = lo
            values,inverse = np.unique(pixels[start:end], return_inverse=True)
        if len(values)>256:
            raise ValueError('P8 row exceeds 256 recipes')
        indices[start:end] = inverse.reshape(end-start,width)
        bands.extend(struct.pack('<HH',end,len(values)))
        bands.extend(values.astype('<u2',copy=False).tobytes())
        start=end
    return indices.tobytes(),struct.pack('<H',len(bands)+2)+bands


class Materials:
    def __init__(self):
        self.hot = bytearray()
        self.cold = bytearray()
        self.offsets = {}
        self.hot_fonts = set()
        self.font_bindings = defaultdict(set)
        self.bindings = defaultdict(set)
        self.full_books = {}

    def add(self, record, resident):
        # Generate columns and used fonts first so common dictionaries stay resident.
        key=(resident,record)
        if key in self.offsets:
            return self.offsets[key]
        dest=self.hot if resident else self.cold
        if not resident:
            if len(record)>2048:
                raise ValueError('HQ cell dictionary exceeds one asset-cache page')
            if len(dest)%2048+len(record)>2048:
                dest.extend(bytes(-len(dest)%2048))
        at=len(dest)
        if resident:
            compact=bytearray(2)
            pos=2
            while pos<len(record):
                end,n=struct.unpack_from('<HH',record,pos)
                colors=record[pos+4:pos+4+2*n]
                ref=self.add(struct.pack('<H',len(colors)+2)+colors,False)
                compact.extend(struct.pack('<HHI',end,n,ref))
                pos+=4+len(colors)
            struct.pack_into('<H',compact,0,len(compact))
            dest.extend(compact)
        else:
            dest.extend(record)
        token=at|(0x80000000 if resident else 0)
        self.offsets[key]=token
        if resident:self.full_books[token]=record
        return token

    def variants(self, palette_page=32768):
        palettes=sorted({pal for values in self.bindings.values() for pal in values})
        ids={pal:i for i,pal in enumerate(palettes)}
        cache={}
        rows=[]
        body=bytearray()
        for token, bindings in self.bindings.items():
            record=self.full_books[token]
            end=len(record)
            pos=2
            pairs=[]
            while pos<end:
                _,n=struct.unpack_from('<HH',record,pos)
                pairs.extend(struct.unpack_from(f'<{n}H',record,pos+4))
                pos+=4+2*n
            pairs=np.asarray(pairs,dtype=np.uint32)
            for pal in sorted(bindings):
                words=np.asarray(pal,dtype=np.uint32)
                a,b=pairs&255,pairs>>8
                ca,cb=words[a>>4],words[b>>4]
                aa=np.where(ca,(a&15)*17,0);ab=np.where(cb,(b&15)*17,0)
                alpha=aa+ab-aa*ab//255
                col=alpha<<24
                for shift in (0,8,16):
                    x,y=(ca>>shift)&255,(cb>>shift)&255
                    black=(x*aa//255)*(255-ab)//255+y*ab//255
                    chan=np.where(aa==0,y,np.where(ab==0,x,np.where(ab==255,y,
                        np.minimum(255,(black*255+alpha-1)//np.maximum(1,alpha)))))
                    col|=np.where(alpha,chan,0)<<shift
                data=col.astype('<u4').tobytes()
                if len(data)>32768:
                    continue  # Rare long forms use live palette resolution.
                addr=cache.get(data)
                if addr is None:
                    if len(body)%32768+len(data)>32768:
                        body.extend(bytes(-len(body)%32768))
                    addr=len(body);body.extend(data);cache[data]=addr
                rows.append((token,ids[pal],addr))
        rows.sort()
        body.extend(bytes(-len(body)%32768))
        body,rows,page=group_palette_banks(body,cache,rows,palette_page)
        tables=b''.join(struct.pack('<16I',*p) for p in palettes)
        tables+=b''.join(struct.pack('<3I',*row) for row in rows)
        return tables,body,len(palettes),len(rows),page
