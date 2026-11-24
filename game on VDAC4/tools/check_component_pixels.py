"""Compare the new object/cropped-texture output with old uncropped HQ forms.

Only the viewport transform is applied to the saved original display lists;
their pixel storage and colors are independent of the new texture cropping.
"""
from concurrent.futures import ProcessPoolExecutor
import hashlib
import importlib.util
import json
import struct
import sys
from PIL import Image,ImageChops
from prepare_roms import ROOT


def compare(frame):
    old=ROOT/f'build/gpu-hq/frame-{frame}';new=ROOT/f'build/gpu-components/frame-{frame}'
    raw=old.with_suffix('.dl').read_bytes();words=struct.unpack(f'<{len(raw)//4}I',raw);dl=[];a=0;size=0;size_at=0;size_hi=0
    for word in words:
        op=word>>24
        if op==0x15:
            a=word&131071;word=(word&~131071)|(152 if a==160 else a)
        elif op==0x29:size_hi=word&15
        elif op==0x08:size=(word>>9)&511;size_at=len(dl)
        if (word&0xc0000000)==0x40000000:
            x=(word>>15)&32767
            if x&16384:x-=32768
            if a==160:
                logical=((x+8)*5+64)//128;width=2*((size*5+8)//16)
                edge=lambda n:((n-16)*64+19)//38
                width_out=edge(logical+width)-edge(logical)
                dl[size_at]=(dl[size_at]&~(511<<9))|(width_out<<9)
                phase=edge(logical)*152+76-(logical-16)*256;dl.append(0x17000000|phase)
                word=(word&~(32767<<15))|(((edge(logical)*16)&32767)<<15)
            elif a==0:
                word&=~(32767<<15)
        dl.append(word)
    path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('old_hq_viewport',path);model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    expected=Image.frombytes('RGB',(1024,768),model.Renderer(old.with_suffix('.ramg').read_bytes()).render(dl))
    actual=Image.open(new.with_suffix('.png')).convert('RGB');difference=ImageChops.difference(expected,actual);bounds=difference.getbbox()
    if bounds:expected.save(new.with_name(new.name+'-expected').with_suffix('.png'));difference.save(new.with_name(new.name+'-difference').with_suffix('.png'))
    return {'frame':frame,'passed':bounds is None,'difference_bounds':bounds,'reference_pixel_sha256':hashlib.sha256(expected.tobytes()).hexdigest()}


def main():
    with ProcessPoolExecutor(max_workers=2) as pool:rows=list(pool.map(compare,(256,257,720,950,1500,2000,3000,12000)))
    report={'passed':all(r['passed'] for r in rows),'frames':rows,'scope':'new cropped textures and SLOT1 object programs equal saved original HQ rendering after exact active-viewport transform'}
    (ROOT/'build/graphics/pixel-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)


if __name__=='__main__':main()
