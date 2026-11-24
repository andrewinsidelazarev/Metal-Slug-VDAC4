"""Build an isolated native-object development DAT, preserving ROM/audio bytes."""
import argparse,hashlib,json,struct,zlib
from pathlib import Path
from prepare_roms import ROOT

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('original',type=Path);p.add_argument('objects',type=Path);p.add_argument('output',type=Path)
    p.add_argument('--audio-bank',type=Path,help='Use a verified replacement audio bank')
    p.add_argument('--audio-hot-prefix',type=int,default=8192);p.add_argument('--max-hot-pages',type=int,default=168);a=p.parse_args()
    if a.audio_hot_prefix<0 or a.max_hot_pages<1:raise ValueError('HOT policy bounds')
    output=a.output.resolve()
    if output==a.original.resolve() or output==ROOT/'build/assets/MSLUG.DAT' or (ROOT/'dist') in output.parents:
        raise ValueError('Development object DAT must remain outside build/assets and dist')
    original=a.original.read_bytes();header=bytearray(original[:2048]);n=struct.unpack_from('<I',header,16)[0]
    prefetch=bytes(header[512:512+12+4*48])
    saved_crc=struct.unpack_from('<I',header,20)[0];struct.pack_into('<I',header,20,0);assert zlib.crc32(header)==saved_crc
    rows=[]
    for i in range(n):
        name,at,length,crc,flags=struct.unpack_from('<16s4I',header,64+i*32);name=name.rstrip(b'\0').decode()
        data=original[at:at+length];assert len(data)==length and zlib.crc32(data)==crc and not flags
        rows.append((name,at,data))
    objects=a.objects.read_bytes();assert objects[:8] in (b'MSOBJDM3',b'MSOBJDM4')
    if a.audio_bank:
        audio=a.audio_bank.read_bytes();manifest=json.loads(a.audio_bank.with_suffix('.json').read_text())
        if not manifest['complete'] or hashlib.sha256(audio).hexdigest()!=manifest['sha256']:
            raise ValueError('Replacement audio bank does not match its manifest')
        rows=[(name,at,audio if name=='AUDIO' else data) for name,at,data in rows]
    sections=[];header=bytearray(2048);out=bytearray(header)
    def append(name,data,align=2048):
        out.extend(bytes(-len(out)%align));at=len(out);out.extend(data);out.extend(bytes(-len(out)%2048))
        struct.pack_into('<16s4I',header,64+len(sections)*32,name.encode(),at,len(data),zlib.crc32(data),0)
        sections.append({'name':name,'offset':at,'bytes':len(data),'crc32':f'{zlib.crc32(data):08x}'})
    for i,(name,at,data) in enumerate(rows[:11]):append('NGPU' if i==9 else name,objects if i==9 else data,32768 if i==9 else 2048)
    # Keep only program-ROM HOT sectors. Old graphics records have moved and
    # are now wholly resident metadata; retaining their old addresses is invalid.
    old={name:(at,data) for name,at,data in rows};prom_at,prom=old['PROM'];prom_new=sections[0]['offset'];sectors=set();audio_sectors=set()
    if 'HOTIDX' in old:
        for sector, in struct.iter_unpack('<I',old['HOTIDX'][1]):
            at=sector*512
            if prom_at<=at and at+512<=prom_at+len(prom):sectors.add((prom_new+at-prom_at)//512)
    if a.audio_hot_prefix:
        audio=old['AUDIO'][1];audio_at=sections[10]['offset'];assert audio[:8]==b'MSAUD001'
        length,count=struct.unpack_from('<I',audio,12)[0],struct.unpack_from('<I',audio,20)[0]
        def pin_audio(at,n):
            if at<0 or n<0 or at+n>len(audio):raise ValueError('Audio HOT extent')
            # Match the effect page cache and cover the complete forward 8-KiB
            # burst, including bytes preceding a non-page-aligned clip start.
            if n:
                first=at//4096*4096;end=min(len(audio),(at+n+4095)//4096*4096)
                audio_sectors.update(range((audio_at+first)//512,(audio_at+end+511)//512))
        pin_audio(0,length)
        for i in range(count):
            row=struct.unpack_from('<12I',audio,64+i*48);kind=row[1]&11
            music=kind in (1,3,8)
            parts=(0,1) if music else (0 if row[6] else 1,)
            for part in parts:
                at,n,frames=row[4+part*3:7+part*3]
                if n:pin_audio(at,min(n,8192 if music else a.audio_hot_prefix))
        sectors.update(audio_sectors)
    # Whole pinned Evo pages avoid a trailing cache fill crossing HOT/EOF.
    for sector in range(prom_new//512,(prom_new+len(prom))//512):
        if not len(sectors)%32:break
        sectors.add(sector)
    sectors=sorted(sectors);hot_pages=len(sectors)//32
    if hot_pages>a.max_hot_pages:raise ValueError(f'HOT requires {hot_pages} pages, budget {a.max_hot_pages}')
    hot=b''.join(out[s*512:(s+1)*512] for s in sectors);assert len(hot)==len(sectors)*512
    if hot:append('HOT',hot,16384);append('HOTIDX',struct.pack('<%dI'%len(sectors),*sectors))
    if prefetch[:8]==b'MSWARM01' and 'NGPU' in old:
        old_at,old_objects=old['NGPU']
        if old_at==sections[9]['offset'] and objects==old_objects:
            count=struct.unpack_from('<I',prefetch,8)[0]
            first=old_at+struct.unpack_from('<I',objects,32)[0]
            if not 1<=count<=48:
                raise ValueError('Graphics prefetch count')
            banks=struct.unpack_from(f'<{count}I',prefetch,12)
            if any(bank%32768 or not first<=bank<=old_at+len(objects)-32768 for bank in banks):
                raise ValueError('Graphics prefetch bank')
            header[512:512+len(prefetch)]=prefetch
    struct.pack_into('<8s4I',header,0,b'MSVDAC4\0',5,2048,len(sections),0);struct.pack_into('<I',header,20,zlib.crc32(header));out[:2048]=header
    output.parent.mkdir(parents=True,exist_ok=True);tmp=output.with_suffix('.tmp');tmp.write_bytes(out);tmp.replace(output)
    report={'development_intermediate':True,'release_ready':False,'format':'MSVDAC4','version':5,'bytes':len(out),
        'sections':{s.pop('name'):s for s in sections},'hot_program_bytes':sum(prom_new<=s*512<prom_new+len(prom) for s in sectors)*512,
        'hot_audio_bytes':len(audio_sectors)*512,'hot_pages':hot_pages,'dynamic_pages_at_existing_221_page_map':221-hot_pages,
        'audio_hot_prefix':a.audio_hot_prefix,'sha256':hashlib.sha256(out).hexdigest(),
        'object_sha256':hashlib.sha256(objects).hexdigest(),'scope':'Native source-bank integration, not HQ or a measured 59 FPS release'}
    output.with_suffix('.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
