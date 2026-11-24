"""Reorder P8 indices and their color recipes, preserving addresses and alpha."""
from collections import Counter, defaultdict
from pathlib import Path
import mmap
import shutil
import struct
import tempfile
import zlib
import numpy as np


def order_indices(n, frequency, affinity, phase):
    remaining=np.ones(n,dtype=np.bool_)
    order=[]
    while len(order)<n:
        count=min(8-(phase+len(order))%8,n-len(order))
        seed=int(np.where(remaining,frequency,-1).argmax())
        line=[seed];remaining[seed]=False
        scores=affinity[seed].copy()
        while len(line)<count:
            idx=int(np.where(remaining,scores+frequency//8,-1).argmax())
            line.append(idx);remaining[idx]=False;scores+=affinity[idx]
        order.extend(line)
    return np.asarray(order)


def atlas_cells(raw, footer):
    if raw[footer+28:footer+36]!=b"MSTILE01":return {}
    at,size,crc,pages,count,banks=struct.unpack_from("<6I",raw,footer+36)
    index=raw[at:at+size]
    assert len(index)==1024+48*pages+2*count and zlib.crc32(index)==crc
    base=(at+size+32767)&~32767
    result={};ordinal=0
    for page,(entry,) in enumerate(struct.iter_unpack("<H",index[:1024])):
        if not entry:continue
        assert entry<=pages
        record=struct.unpack_from("<8I8H",index,1024+48*(entry-1))
        for part,mask in enumerate(record[:8]):
            assert record[8+part]==ordinal
            while mask:
                bit=mask&-mask
                key=page*256+part*32+bit.bit_length()-1
                slot,=struct.unpack_from("<H",index,1024+48*pages+2*ordinal)
                assert slot<29*banks
                result[key]=base+32768*(slot//29)+1120*(slot%29)
                ordinal+=1;mask^=bit
    assert ordinal==count and len(set(result.values()))==count
    return result


def rewrite(source,dest,include_sprites=False):
    source,dest=Path(source),Path(dest)
    if source.resolve()==dest.resolve():raise ValueError("distinct DATs required")
    with source.open("rb") as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as raw:
        tag,_,directory,textures,_,columns,parts,strip_bytes,hot=struct.unpack_from("<8s8I",raw,24)
        if tag!=b"MSHQ640B":raise ValueError("native HQ catalogue required")
        crc,cold_bytes,colors,variants,palette_bytes=struct.unpack_from("<5I",raw,directory+139264//2)
        metadata=textures+32768*((131072+28)//29+2*((4096+112)//113))
        strips=metadata+4*139264+24*columns
        variant_at=strips+16*parts+64*colors
        hot_at=variant_at+12*variants
        assert zlib.crc32(raw[metadata:hot_at+hot])==crc
        image=(hot_at+hot+32767)&~32767
        palette=image+strip_bytes
        cold=palette+palette_bytes
        assert cold+cold_bytes<=len(raw)
        parents=[];counts=[]
        def root(k):
            while k!=parents[k]:
                parents[k]=parents[parents[k]]
                k=parents[k]
            return k
        def join(a,b):
            a,b=root(a),root(b)
            if a!=b:parents[b]=a
        # Same complete region must undergo one permutation. A partial alias or
        # an unmodified cell/font user protects all the linked regions.
        resources=defaultdict(dict);ban=set()
        def link(kind,start,size,k):
            key=(start,start+size)
            known=resources[kind]
            if key in known:
                prev=known[key]
                if k<0 or prev<0:
                    if k>=0:ban.add(k)
                    if prev>=0:ban.add(prev)
                    known[key]=-1
                else:join(k,prev)
            else:known[key]=k
        def bands(token):
            at=hot_at+(token&0x7fffffff)
            size,=struct.unpack_from("<H",raw,at)
            assert token>>31 and size>=10 and (size-2)%8==0 and at+size<=hot_at+hot
            return struct.iter_unpack("<HHI",raw[at+2:at+size])
        books=np.frombuffer(raw[metadata:metadata+4*139264],dtype="<u4").tolist()
        cell_tokens=set(books)
        token_bands={}
        for off,top,lines,width,_,_,_,token in struct.iter_unpack("<IHH4BI",raw[strips:strips+16*parts]):
            prev=0;nodes=[]
            for bottom,n,ref in bands(token):
                assert 0<n<=256 and bottom>prev and struct.unpack_from("<H",raw,cold+ref)[0]==2+2*n
                k=len(parents);parents.append(k);counts.append(n);nodes.append(k)
                link("pixels",image+off+prev*width,(bottom-prev)*width,k)
                link("recipes",cold+ref+2,2*n,k)
                prev=bottom
            assert prev==(top+lines)*35//16-top*35//16
            token_bands[token]=nodes
        strip_band_count=len(counts)
        atlas=atlas_cells(raw,directory+139264//2) if include_sprites else {}
        selected={books[cell] for cell in atlas}
        cell_bands={}
        for token in selected:
            definitions=[]
            if token>>31:
                definitions=[(bottom,n,cold+ref+2) for bottom,n,ref in bands(token)]
            else:
                start=cold+token
                size,=struct.unpack_from("<H",raw,start)
                pos=2
                while pos<size:
                    bottom,n=struct.unpack_from("<HH",raw,start+pos)
                    definitions.append((bottom,n,start+pos+4))
                    pos+=4+2*n
                assert pos==size
            nodes=[]
            for bottom,n,ref in definitions:
                assert 0<n<=256
                k=len(parents);parents.append(k);counts.append(n)
                link("recipes",ref,2*n,k)
                nodes.append((bottom,k))
            cell_bands[token]=nodes
        selected_cells=0
        for cell,token in enumerate(books):
            if token not in selected or not (raw[directory+cell//2]>>((cell%2)*4)&1):continue
            if cell<131072:
                width=32;height=35
                base=textures+(cell//29)*32768+(cell%29)*1120
            else:
                width=16;height=18
                font,glyph=divmod(cell-131072,4096)
                base=textures+((131072+28)//29+font*((4096+112)//113)+glyph//113)*32768+glyph%113*288
            alias=atlas.get(cell)
            if alias is not None:
                assert raw[base:base+width*height]==raw[alias:alias+width*height]
            top=0
            for bottom,k in cell_bands[token]:
                assert top<bottom<=height
                link("pixels",base+top*width,(bottom-top)*width,k)
                if alias is not None:link("atlas_pixels",alias+top*width,(bottom-top)*width,k)
                top=bottom
            assert top==height
            selected_cells+=1
        for token in cell_tokens-selected:
            if token>>31:
                for _,n,ref in bands(token):link("recipes",cold+ref+2,2*n,-1)
            else:
                size=struct.unpack_from("<H",raw,cold+token)[0]
                link("recipes",cold+token,size,-1)
        for token,_,off in struct.iter_unpack("<3I",raw[variant_at:hot_at]):
            if off>>31:
                n=((off>>23)&255)+1
                nodes=cell_bands.get(token)
                if nodes:assert len(nodes)==1 and counts[nodes[0][1]]==n
                link("colors",palette+(off&0x7fffff),4*n,nodes[0][1] if nodes else -1)
                continue
            nodes=([k for _,k in cell_bands[token]] if token in selected else
                   None if token in cell_tokens else token_bands.get(token))
            assert token>>31
            for j,(_,n,_) in enumerate(bands(token)):
                link("colors",palette+off,4*n,-1 if nodes is None else nodes[j])
                off+=4*n
        for spans in resources.values():
            live=[]
            for (lo,hi),k in sorted(spans.items()):
                live=[(end,node) for end,node in live if end>lo]
                if live:
                    if k>=0:ban.add(k)
                    ban.update(node for _,node in live if node>=0)
                live.append((hi,k))
        skip={root(k) for k in ban}
        groups=defaultdict(lambda:defaultdict(list))
        for k,n in enumerate(counts):
            if counts[root(k)]!=n:skip.add(root(k))
        for kind,spans in resources.items():
            for region,k in spans.items():
                if k>=0 and root(k) not in skip:groups[root(k)][kind].append(region)
        stats=Counter(all_strip_bands=strip_band_count,cell_bands=len(counts)-strip_band_count,
                      selected_cells=selected_cells,groups=len(groups),protected_groups=len(skip))
        with tempfile.NamedTemporaryFile(dir=dest.parent,delete=False) as file:temp=Path(file.name)
        try:
            shutil.copyfile(source,temp)
            with temp.open("r+b") as f,mmap.mmap(f.fileno(),0) as new:
                for k,group in groups.items():
                    n=counts[k]
                    frequency=np.zeros(n,np.int64);pairs=np.zeros((n,n),np.int64)
                    for lo,hi in group["pixels"]:
                        v=np.frombuffer(raw[lo:hi],dtype=np.uint8).astype(np.int32)
                        assert len(v) and v.max()<n
                        frequency+=np.bincount(v,minlength=n)
                        for lag,weight in ((1,4),(2,2),(4,1)):
                            pairs+=weight*np.bincount(v[:-lag]*n+v[lag:],minlength=n*n).reshape(n,n)
                    pairs+=pairs.T.copy()
                    phases=Counter((lo//4)%8 for lo,_ in group["colors"])
                    phase=phases.most_common(1)[0][0] if phases else 0
                    order=order_indices(n,frequency,pairs,phase)
                    inverse=np.argsort(order).astype("u1")
                    if np.array_equal(order,np.arange(n)):continue
                    for kind,dtype in (("recipes","<u2"),("colors","<u4")):
                        for lo,hi in group[kind]:
                            c=np.frombuffer(raw[lo:hi],dtype=dtype)
                            data=c[order]
                            assert np.array_equal(data[inverse],c)
                            new[lo:hi]=data.tobytes()
                            stats[kind+"_tables"]+=1
                    for lo,hi in group["pixels"]+group["atlas_pixels"]:
                        v=np.frombuffer(raw[lo:hi],dtype="u1");data=inverse[v]
                        assert np.array_equal(order[data],v)
                        new[lo:hi]=data.tobytes();stats["texture_bytes"]+=len(data)
            temp.replace(dest)
        finally:temp.unlink(missing_ok=True)
    return dict(stats)

if __name__=="__main__":
    import argparse
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source",type=Path);parser.add_argument("dest",type=Path)
    parser.add_argument("--sprites",action="store_true",help="include atlas cells and all cells sharing their palettes")
    args=parser.parse_args()
    print(rewrite(args.source,args.dest,args.sprites))
