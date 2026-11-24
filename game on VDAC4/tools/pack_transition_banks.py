"""Embed recorded NGPU bank lists in a version-5 DAT header."""
import argparse
import json
import shutil
import struct
import zlib
from pathlib import Path

BANK=32768
TABLE=1104
LIMIT=(1280-TABLE-20)//2


def pack_scroll(header, groups, base, extent, layout):
    if not groups:
        return
    offset=1920
    if len(groups)>4 or header[1280:1288]!=b"MSZIP002" or any(header[offset:]):
        raise ValueError("Scroll table requires a free dense DAT header tail")
    table=bytearray(struct.pack("<8sIB3x",b"MSCROL01",layout,len(groups)))
    windows=[]
    for group in groups:
        route={"second_demo":1,"mission":2,"first_demo":3}[group["route"]]
        first,last=group["begin_x"],group["end_x"]
        files=[int(value,16) for value in group["banks"]]
        if not 0<first<last<=0x7fff or not files or len(files)>255 or len(files)!=len(set(files)):
            raise ValueError("Invalid scroll window")
        if any(route==r and first<b and a<last for r,a,b in windows):
            raise ValueError("Overlapping scroll windows")
        if any(at<base or at+BANK>base+extent or (at-base)%BANK for at in files):
            raise ValueError("Scroll bank outside NGPU")
        windows.append((route,first,last))
        table.extend(struct.pack("<BBHH",route,len(files),first,last))
        table.extend(struct.pack(f"<{len(files)}H",*((at-base)//BANK for at in files)))
    if len(table)>len(header)-offset:
        raise ValueError("Scroll bank table exceeds the DAT header")
    header[offset:offset+len(table)]=table


def pack(source, output, plan):
    with source.open("rb") as inp:
        header=bytearray(inp.read(2048))
        magic,version,length,_,crc=struct.unpack_from("<8s4I",header)
        struct.pack_into("<I",header,20,0)
        if (magic,version,length)!=(b"MSVDAC4\0",5,2048) or zlib.crc32(header)!=crc:
            raise ValueError("Invalid base DAT header")
        tag,base,extent,layout,_=struct.unpack_from("<16s4I",header,64+9*32)
        if tag.rstrip(b"\0")!=b"NGPU" or layout!=int(plan["ngpu_crc32"],16):
            raise ValueError("The capture uses another NGPU layout")
        demo=[int(s,16) for s in plan["attract_return"]]
        start=[int(s,16) for s in plan["game_start"]]
        follow=[int(s,16) for s in plan.get("attract_follow",[])]
        demo+=follow
        common=[int(s,16) for s in plan.get("attract_common_intro",[])]
        route=common+[int(s,16) for s in plan.get("attract_second_intro",[])]
        mission=[int(s,16) for s in plan.get("mission_entry",[])]
        extended=bool(route or mission)
        if plan.get("scroll_windows") and not extended:
            raise ValueError("Scroll windows require an extended intro table")
        banks=demo+start+route+mission
        if (not demo or not start or len(banks)>(LIMIT if extended else 48) or len(set(demo))!=len(demo)
                or any(not group or len(set(group))!=len(group) for group in ((start,route,mission) if extended else (start,)))
                or any(header[TABLE:(1280 if extended else TABLE+16+2*48)])):
            raise ValueError("Invalid or overlapping transition table")
        if any(file<base or file+ BANK>base+extent or (file-base)%BANK for file in banks):
            raise ValueError("Bank outside NGPU")
        struct.pack_into("<8sBBBBI",header,TABLE,b"MSCUT002" if extended else b"MSCUT001",len(demo),len(start),len(follow),0,layout)
        if extended:struct.pack_into("<BBB",header,TABLE+16,len(route),len(mission),len(common))
        struct.pack_into(f"<{len(banks)}H",header,TABLE+(20 if extended else 16),*[(file-base)//BANK for file in banks])
        pack_scroll(header,plan.get("scroll_windows",[]),base,extent,layout)
        struct.pack_into("<I",header,20,zlib.crc32(header))
        with output.open("xb") as out:
            out.write(header)
            shutil.copyfileobj(inp,out,1024*1024)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("plan",type=Path)
    args=parser.parse_args()
    pack(args.source,args.output,json.loads(args.plan.read_text(encoding="utf-8")))
