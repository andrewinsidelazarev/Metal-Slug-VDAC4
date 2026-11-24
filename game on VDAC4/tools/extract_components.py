"""Export background planes, native sprite batches, panels and FIX fonts.

Category comes from the NGH-201 map writer / UI allocation, not pixel shapes.
The ordered exported components must reconstruct the original raster exactly.
"""
import json
import re
from pathlib import Path
import numpy as np
from PIL import Image
from component_plan import read,sprite_strips
from prepare_roms import ROOT

MASKS=[0x0100,0x0110,0x1110,0x1114,0x5114,0x5154,0x5554,0x5555,0x5755,0x575d,0xd75d,0xd7dd,0xf7dd,0xf7df,0xffdf,0xffff]

def main():
    header=(ROOT/'include/graphics_layout.h').read_text()
    define=lambda n:int(re.search(r'#define '+n+r' (0x[0-9A-Fa-f]+|[0-9]+)u',header)[1],0)
    low=define('MS_BACKGROUND_WRITER_FIRST');high=define('MS_BACKGROUND_WRITER_END');panel=define('MS_PANEL_SPRITE_FIRST')
    manifest=json.loads((ROOT/'build/assets/MSLUG.json').read_text());dat=(ROOT/'build/assets/MSLUG.DAT').read_bytes()
    def section(name):s=manifest['sections'][name];return dat[s['offset']:s['offset']+s['bytes']]
    packed=np.frombuffer(section('C4'),dtype='uint8');c4=np.empty(packed.size*2,dtype='uint8');c4[0::2]=packed&15;c4[1::2]=packed>>4;c4=c4.reshape(-1,16,16)
    glyphs=[np.frombuffer(section(name),dtype='uint8').reshape(-1,8,8) for name in ('FIXC','FIXB')]
    reports=[];inventory={name:set() for name in ('backgrounds','sprites','panels','fonts')}
    for path in sorted((ROOT/'build/components').glob('*.plan')):
        try:p=read(path)
        except ValueError:continue
        out=ROOT/'build/graphics'/path.stem;out.mkdir(parents=True,exist_ok=True)
        ordered=[];current=None
        def save(kind,key,pixels,tiles,sprites):
            image=Image.fromarray(pixels,'RGBA');bbox=image.getbbox()
            if not bbox:return
            folder=out/kind;folder.mkdir(exist_ok=True);name=f'{len(ordered):03}-{key:06X}.png';image.crop(bbox).save(folder/name)
            ordered.append({'kind':kind,'asset':f'{kind}/{name}','bounds':list(bbox),'sprites':sprites,'source_tiles':sorted(tiles)})
            inventory[kind].update(tiles)
        bg=np.zeros((224,320,4),dtype='uint8')
        for y,argb in enumerate(p.backdrop):bg[y,:,0]=(argb>>16)&255;bg[y,:,1]=(argb>>8)&255;bg[y,:,2]=argb&255;bg[y,:,3]=255
        save('backgrounds',0,bg,set(),[])
        for sprite in range(381):
            if p.first[sprite]==65535:continue
            kind='backgrounds' if low<=p.writers[sprite]<high else ('panels' if sprite>=panel else 'sprites')
            # A2 identifies the original shape batch; backgrounds remain split
            # into their ordered map columns, including foreground scenery.
            key=(kind,p.owners[sprite] if kind!='backgrounds' else sprite//32)
            if current is None or current[0]!=key:
                if current:save(current[0][0],current[0][1],current[1],current[2],current[3])
                current=[key,np.zeros((224,320,4),dtype='uint8'),set(),[]]
            current[3].append(sprite)
            for s in sprite_strips(p,sprite):
                mask=MASKS[s.width-1]
                for y in range(s.height):
                    code=s.rows[y];tile=code&131071;row=(code>>17)&15;palette=p.palettes[s.row_palettes[y]];x=s.x;current[2].add(tile)
                    for sx in range(16):
                        if not (mask&(1<<sx)):continue
                        pen=int(c4[tile,row,15-sx if code&(1<<21) else sx])
                        if pen and 0<=x<320:
                            c=palette[pen];current[1][s.y+y,x]=((c>>16)&255,(c>>8)&255,c&255,255)
                        x+=1
        if current:save(current[0][0],current[0][1],current[1],current[2],current[3])
        pixels=np.zeros((224,320,4),dtype='uint8');tiles=set()
        for y in range(224):
            f=p.fix[y]
            for col,code in enumerate(f.cells):
                tile=code&4095;pal=p.palettes[f.palettes[code>>12]];tiles.add((int(f.bios)<<12)|tile)
                for x in range(8):
                    pen=int(glyphs[int(f.bios)][tile,(y+16)&7,x])
                    if pen:c=pal[pen];pixels[y,col*8+x]=((c>>16)&255,(c>>8)&255,c&255,255)
        save('fonts',0,pixels,tiles,[])
        result=Image.new('RGBA',(320,224))
        for item in ordered:
            image=Image.open(out/item['asset']);result.alpha_composite(image,tuple(item['bounds'][:2]))
        original=Image.frombytes('RGBA',(320,224),path.with_suffix('.argb').read_bytes(),'raw','BGRA')
        expected=np.asarray(original)[:,:,:3];actual=np.asarray(result)[:,:,:3];different=int(np.count_nonzero(np.any(expected!=actual,axis=2)))
        if different:raise ValueError(f'Component split lost {different} pixels in {path.stem}')
        result.save(out/'recombined.png')
        (out/'components.json').write_text(json.dumps({'pixel_exact':True,'ordered_components':ordered},indent=2)+'\n')
        reports.append({'frame':path.stem,'pixel_exact':True,'components':len(ordered),'kinds':{name:sum(c['kind']==name for c in ordered) for name in inventory}})
    output=ROOT/'build/graphics';output.mkdir(exist_ok=True)
    for kind,tiles in inventory.items():(output/f'{kind}.json').write_text(json.dumps({'kind':kind,'observed_tile_ids':sorted(tiles),'count':len(tiles),'coverage':'captured native frames; unobserved ROM objects remain in the complete HQ pool'},indent=2)+'\n')
    (output/'report.json').write_text(json.dumps({'passed':bool(reports),'frames':reports,'categories':{n:len(v) for n,v in inventory.items()}},indent=2)+'\n')
    print(json.dumps(reports,indent=2))


if __name__=='__main__':main()
