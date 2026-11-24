"""Install a contiguous resident Ogg Opus effects catalog in an existing v5 DAT."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import zlib

from pack_graphics_banks import HEAD, aligned, require, section


def reclaim_hot_pages(image, header, audio, size, first_effect):
    """The Evo cache pins whole 16 KiB pages. Keep program and music sectors."""
    _, hot, old_bytes, _, _ = section(header, 11)
    _, index, index_bytes, _, _ = section(header, 12)
    require(old_bytes % 16384 == 0 and index_bytes == old_bytes // 512 * 4, "HOT extent")
    original = [sector for (sector,) in struct.iter_unpack("<I", image[index:index + index_bytes])]
    require(original == sorted(set(original)), "HOT index order")
    kept = {sector for sector in original if not audio + first_effect <= sector * 512 < audio + size}
    target = aligned(len(kept), 32)
    for sector in range(audio // 512, (audio + first_effect) // 512):
        if len(kept) == target:
            break
        kept.add(sector)
    require(0 < len(kept) == target <= len(original), "HOT page alignment")
    new_index = bytearray()
    payload = bytearray()
    for sector in sorted(kept):
        at = sector * 512
        require(at + 512 <= hot, "HOT source bounds")
        payload.extend(image[at:at + 512])
        new_index.extend(struct.pack("<I", sector))
    image[hot:hot + old_bytes] = payload + bytes(old_bytes - len(payload))
    image[index:index + index_bytes] = new_index + bytes(index_bytes - len(new_index))
    for i, part in ((11, payload), (12, new_index)):
        struct.pack_into("<II", header, 64 + i * 32 + 20, len(part), zlib.crc32(part))
    return (old_bytes - len(payload)) // 16384


def opus_packets(ogg, channels, frames):
    """Keep the original Opus packets, pre-skip and end trim, omitting Ogg framing in RAM."""
    packets=[];partial=bytearray();pos=0;sequence=0;end=None
    while pos<len(ogg):
        magic,version,flags,granule,serial,page,_,n=struct.unpack_from("<4sBBQIIIB",ogg,pos)
        require(magic==b"OggS" and not version and page==sequence and end is None
                and bool(flags&1)==bool(partial), "Invalid Ogg page sequence")
        if not page:stream_serial=serial
        require(serial==stream_serial,"Chained Ogg stream")
        laces=ogg[pos+27:pos+27+n];pos+=27+n
        for length in laces:
            require(pos+length<=len(ogg),"Truncated Ogg packet")
            partial+=ogg[pos:pos+length];pos+=length
            if length<255:packets.append(bytes(partial));partial.clear()
        if flags&4:end=granule
        sequence+=1
    require(len(packets)>=3 and not partial and end is not None and packets[0][:8]==b"OpusHead"
            and packets[0][9]==channels and packets[1][:8]==b"OpusTags","Invalid Ogg Opus headers")
    skip=struct.unpack_from("<H",packets[0],10)[0];audio=packets[2:]
    require(abs((end-skip)*44100-frames*48000)<=48000 and end<=len(audio)*960,"Opus timing mismatch")
    require(all(0<len(p)<=1275 for p in audio),"Invalid Opus packet size")
    return struct.pack("<4sIII",b"OP20",skip,end-skip,len(audio))+b"".join(struct.pack("<H",len(p))+p for p in audio)


def install(source, index_file, output):
    require(source.resolve()!=output.resolve(), "Use a separate output")
    index=json.loads(index_file.read_text())
    files={r["name"]:r for r in index["rows"]}
    image=bytearray(source.read_bytes())
    h=bytearray(image[:HEAD])
    require(h[:8]==b"MSVDAC4\0" and not any(h[1056:1072]), "Unexpected game header")
    old_crc=struct.unpack_from("<I",h,20)[0]
    struct.pack_into("<I",h,20,0)
    require(zlib.crc32(h)==old_crc,"DAT header CRC")
    _,base,size,old_crc,_=section(h,10)
    data=memoryview(image)[base:base+size]
    require(data[:8]==b"MSAUD001" and zlib.crc32(data)==old_crc,"Original audio bank CRC")
    head_size,rate,count=struct.unpack_from("<3I",data,12)
    require(rate==44100,"Audio rate")
    rows=[list(row) for row in struct.iter_unpack("<12I",data[64:64+count*48])]
    music_end=max(row[j]+row[j+1] for row in rows if row[1]&11!=9 for j in (4,7))
    first=aligned(music_end,2048);pos=first;effects=0;used=set()
    for row in rows:
        if row[1]&11!=9:
            continue
        for j in (4,7):
            dest,length,_=row[j:j+3]
            if length:data[dest:dest+length]=bytes(length)
    for i,row in enumerate(rows):
        if row[1]&11!=9:
            continue
        row[1]=(row[1]&4)|10;effects+=1
        for number,j in enumerate((4,7)):
            if not row[j+2]:continue
            name=f"{row[0]:05x}-{number}.ogg"
            entry=files[name]
            encoded=(index_file.parent/name).read_bytes()
            require(entry["channels"]==row[3] and entry["frames"]==row[j+2] and len(encoded)==entry["bytes"]
                    and encoded[:4]==b"OggS" and pos+len(encoded)<=size,"Wrong effect "+name)
            encoded=opus_packets(encoded,row[3],row[j+2])
            require(pos+len(encoded)<=size,"Packet arena overflow")
            data[pos:pos+len(encoded)]=encoded
            row[j:j+2]=[pos,len(encoded)]
            used.add(name);pos+=len(encoded)
        struct.pack_into("<12I",data,64+i*48,*row)
    require(len(used)==len(files) and effects==index["effects"],"Incomplete SFX catalog")
    struct.pack_into("<I",data,24,0)
    struct.pack_into("<I",data,24,zlib.crc32(data[:head_size]))
    struct.pack_into("<I",h,64+10*32+24,zlib.crc32(data))
    struct.pack_into("<8sII",h,1056,b"MSFXOP01",pos-first,zlib.crc32(data[first:pos]))
    freed_pages=reclaim_hot_pages(image,h,base,size,first)
    struct.pack_into("<I",h,20,zlib.crc32(h))
    image[:HEAD]=h
    output.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=output.parent,delete=False) as tmp:
        path=Path(tmp.name)
    try:
        path.write_bytes(image)
        with path.open("rb") as f:digest=hashlib.file_digest(f,"sha256").hexdigest()
        require(digest==hashlib.sha256(image).hexdigest(),"DAT write/readback mismatch")
        path.replace(output)
    finally:path.unlink(missing_ok=True)
    return {"effects":effects,"parts":len(used),"bytes":pos-first,"freed_evo_pages":freed_pages,"sha256":digest}


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("source","index","output"):p.add_argument(name,type=Path)
    args=p.parse_args()
    print(json.dumps(install(args.source,args.index,args.output)))

