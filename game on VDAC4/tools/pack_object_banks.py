"""Repack prepared object resources into aligned 32 KiB direct-DMA banks."""
import argparse,json,struct,zlib,hashlib
from pathlib import Path

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('input',type=Path);p.add_argument('output',type=Path);p.add_argument('--sources',type=Path);a=p.parse_args()
    raw=a.input.read_bytes();h=list(struct.unpack_from('<32I',raw));assert raw[:8]==b'MSOBJDM2' and h[2]==2 and h[21]==2
    sources=list(struct.iter_unpack('<4I4H',raw[h[6]:h[6]+h[4]*24]));parts=list(struct.iter_unpack('<3IH2B',raw[h[7]:h[7]+h[5]*16]));ranks={}
    if a.sources:
        original=a.sources.read_bytes();sh=struct.unpack_from('<8s6I',original);m=json.loads(original[sh[4]:sh[4]+sh[5]])
        ranks={struct.unpack('<4I',bytes.fromhex(r['dma_key'])):(r['kind'],r['sort_tile']) for r in m['resources']}
    order=sorted(sources,key=lambda s:(*ranks.get(tuple(s[:4]),(0,0)),s[4]))
    index=b''.join(struct.pack('<4I4H',*s) for s in sources);index_at=4096;parts_at=(index_at+len(index)+4095)&~4095
    bank_bytes=32768;data_at=(parts_at+len(parts)*16+bank_bytes-1)&~(bank_bytes-1)
    banks=[];used=bank_bytes;relocated={};new_parts=parts[:]
    def store(at,n):
        nonlocal used
        key=(at,n)
        if key in relocated:return relocated[key]
        if n>bank_bytes or n%512:raise ValueError('Prepared part exceeds 32 KiB bank')
        if used+n>bank_bytes:banks.append(bytearray(bank_bytes));used=0
        target=data_at+(len(banks)-1)*bank_bytes+used;banks[-1][used:used+n]=raw[at:at+n];used+=n;relocated[key]=target;return target
    part_order=[];seen=set()
    for source in order:
        first,count=source[4:6]
        for i in range(first,first+count):
            if i not in seen:seen.add(i);part_order.append(i)
    part_order.extend(i for i in range(h[5]) if i not in seen)
    for i in part_order:
        at,box,opaque,n,pal,mask=parts[i];new_parts[i]=(store(at,n),box,opaque,n,pal,mask)
    font_starts=[]
    for bank in range(2):
        font_starts.append(data_at+len(banks)*bank_bytes);start=h[24+bank]
        for page in range(128):banks.append(bytearray(raw[start+page*32768:start+(page+1)*32768]))
    part_data=b''.join(struct.pack('<3IH2B',*r) for r in new_parts)
    header=bytearray(raw[:4096]);header[:8]=b'MSOBJDM3';h[2]=3;h[6]=index_at;h[7]=parts_at;h[8]=data_at;h[9]=data_at+len(banks)*bank_bytes
    h[10]=zlib.crc32(index);h[11]=zlib.crc32(part_data);h[22]=15;h[23]=bank_bytes;h[24:26]=font_starts
    struct.pack_into('<30I',header,8,*h[2:]);out=bytearray(header);out.extend(index);out.extend(bytes(parts_at-len(out)));out.extend(part_data);out.extend(bytes(data_at-len(out)))
    for b in banks:out.extend(b)
    assert len(out)==h[9];a.output.parent.mkdir(parents=True,exist_ok=True);a.output.write_bytes(out)
    # Independently compare every relocated source byte, including all fonts.
    for old,new in zip(parts,new_parts):assert raw[old[0]:old[0]+old[3]]==out[new[0]:new[0]+new[3]]
    for bank in range(2):assert raw[struct.unpack_from('<I',raw,(24+bank)*4)[0]:struct.unpack_from('<I',raw,(24+bank)*4)[0]+4194304]==out[font_starts[bank]:font_starts[bank]+4194304]
    report={'development_intermediate':True,'release_ready':False,'quality':'native P8; HQ and target integration still required',
        'format':'MSOBJDM3','bank_bytes':bank_bytes,'bank_count':len(banks),'resources':h[4],'parts':h[5],
        'resident_metadata_bytes':len(index)+len(part_data),'runtime_metadata_reads':0,'bytes':len(out),
        'all_relocated_payloads_identical':True,'resource_order':'kind, native nonempty ROM tile, original source order',
        'source_sha256':hashlib.sha256(raw).hexdigest(),'sha256':hashlib.sha256(out).hexdigest()}
    a.output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
