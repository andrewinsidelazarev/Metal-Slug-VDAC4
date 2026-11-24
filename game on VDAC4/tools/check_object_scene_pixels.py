"""Compare prepared-object GPU output with raw C4/FIX native scene rendering.

The independent reference starts with native VRAM and packed ROM indices, not
the object catalogue, prepared parts, geometry spans or GPU display list.
"""
import argparse, importlib.util, json, struct, sys
from pathlib import Path
import numpy as np
from PIL import Image
from prepare_roms import ROOT
from decompose_native_scene import parse


def native(scene, sections, palette4444=False):
    v = scene['vram']; raw = scene['raw']; h = struct.unpack_from('<16I', raw)
    palette = np.frombuffer(raw, dtype='<u2', count=4096, offset=h[8]+h[12]*8192).astype('uint32')
    dark = palette >> 15
    channels = [((palette >> 7) & 30) | ((palette >> 14) & 1),
                ((palette >> 3) & 30) | ((palette >> 13) & 1),
                ((palette << 1) & 30) | ((palette >> 12) & 1)]
    colors = np.stack([((c*2+(1-dark))*255//63).astype('uint8') for c in channels], axis=1)
    out = np.broadcast_to(colors[4095], (224, 320, 3)).copy()
    background=colors[4095].copy()
    if palette4444:
        # Actual FT 4-bit expansion, verified in the primary RTL/model.
        levels=np.array([0,17,33,50,67,84,101,118,135,152,169,186,203,220,237,254],dtype='uint8')
        colors=levels[colors>>4]
    c4 = np.frombuffer(sections['C4'], dtype='uint8').reshape(-1,16,8)
    fix = np.frombuffer(sections['FIXB' if scene['bios_font'] else 'FIXC'], dtype='uint8').reshape(-1,8,8)
    zoom = sections['ZOOM']
    # This is the hardware LSPC survivor table, not an affine approximation.
    masks = [0x0100,0x0110,0x1110,0x1114,0x5114,0x5154,0x5554,0x5555,
             0x5755,0x575d,0xd75d,0xd7dd,0xf7dd,0xf7df,0xffdf,0xffff]
    columns=[]; x=y=rows=zx=zy=0
    for n in range(381):
        ctl=v[0x8200+n]; z=v[0x8000+n]
        if ctl&64:x=(x+zx+1)&511;zx=z>>8&15
        else:x=v[0x8400+n]>>7;y=512-(ctl>>7);rows=ctl&63;zx=z>>8&15;zy=z&255
        if rows:columns.append((n,x,y,rows,zx,zy))
    for line in range(224):
        scan=line+16; drawn=0
        for n,x,y,rows,zx,zy in columns:
            last=(y+min(rows,32)*16-1)&511
            on=(y<=scan<=last) if last>=y else (scan>=y or scan<=last)
            if not on:continue
            drawn+=1
            if drawn>96:break
            if 320<=x<=496:continue
            sl=(scan-y)&511; zl=sl&255; invert=bool(sl&256)
            if invert:zl^=255
            if rows>32:
                zl%=2*(zy+1)
                if zl>zy:zl=2*(zy+1)-1-zl;invert=not invert
            value=zoom[zy*256+zl]; tile=value>>4; row=value&15
            if invert:tile^=31;row^=15
            code=v[n*64+tile*2]; attr=v[n*64+tile*2+1]
            code|=(attr<<12)&0xf0000
            if attr&8:code=(code&~7)|(scene['animation_counter']&7)
            elif attr&4:code=(code&~3)|(scene['animation_counter']&3)
            if attr&2:row^=15
            px=x
            for source_x in range(16):
                if not (masks[zx]>>source_x&1):continue
                sx=15-source_x if attr&1 else source_x
                packed=int(c4[code&0x1ffff,row,sx//2]); pen=(packed>>(4*(sx&1)))&15
                if pen and px<320:out[line,px]=colors[(attr>>8)*16+pen]
                px=(px+1)&511
        for col in range(40):
            entry=v[0x7000+col*32+(scan>>3)]
            pens=fix[entry&4095,scan&7]; active=pens!=0
            out[line,col*8:col*8+8][active]=colors[(entry>>12)*16+pens[active]]
    return out, background


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('captures',type=Path);p.add_argument('actual',type=Path);p.add_argument('--palette4444',action='store_true');a=p.parse_args()
    m=json.loads((ROOT/'build/assets/MSLUG.json').read_text());sections={}
    with (ROOT/'build/assets/MSLUG.DAT').open('rb') as f:
        for key in ('C4','FIXC','FIXB','ZOOM'):
            s=m['sections'][key];f.seek(s['offset']);sections[key]=f.read(s['bytes'])
    model_path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('native_primary_ft',model_path);model=importlib.util.module_from_spec(spec)
    sys.modules[spec.name]=model;spec.loader.exec_module(model)
    cases=[]
    for path in sorted(a.captures.glob('scene-*.bin')):
        s=parse(path);s['raw']=path.read_bytes();frame=s['frame'];small,background=native(s,sections,a.palette4444)
        expected=np.broadcast_to(background,(768,1024,3)).copy()
        expected[2:767]=small[((np.arange(2,767)-2)*75+37)//256][:, (np.arange(1024)*76+38)//256+8]
        prefix=a.actual/f'frame-{frame}';ram=prefix.with_suffix('.ramg').read_bytes();raw=prefix.with_suffix('.dl').read_bytes()
        dl=struct.unpack('<%dI'%(len(raw)//4),raw);actual=np.frombuffer(model.Renderer(ram).render(dl),dtype='uint8').reshape(768,1024,3)
        different=int(np.count_nonzero(np.any(expected!=actual,axis=2)))
        Image.fromarray(expected).save(a.actual/f'reference-{frame}.png')
        Image.fromarray(actual).save(prefix.with_suffix('.png'))
        cases.append({'frame':frame,'different_pixels':different})
        print(cases[-1],flush=True)
    report={'passed':all(not c['different_pixels'] for c in cases),'cases':cases,'palette_format':15 if a.palette4444 else 16,
            'scope':'Independent raw packed C4/FIX + LSPC scanline renderer versus prepared complete source GPU spans; same captured native input.'}
    (a.actual/'native-pixel-report.json').write_text(json.dumps(report,indent=2)+'\n')
    if not report['passed']:raise SystemExit(1)

if __name__=='__main__':main()
