"""Verify the real FT812 splash transform, clipped progress and hardware shadows."""
import hashlib
import importlib.util
import json
import struct
import sys
from PIL import Image,ImageChops
from prepare_roms import ROOT
from build_loader_art import ART_STEP_Y,PALETTE,LABEL_X,LABEL_Y,LABEL_PITCH,LABEL_SLOTS,FONT,BAR_Y


def main():
    model_path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('loader_ft_model',model_path)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    out=ROOT/'build/launcher';meta=json.loads((out/'splash.json').read_text())
    ram=b''.join((out/f'splash_{i:02}.bin').read_bytes() for i in range(meta['pages']))
    raw=(out/'splash.dl').read_bytes();words=list(struct.unpack(f'<{len(raw)//4}I',raw))
    assert len(words)<=2048 and 0x19000000|ART_STEP_Y in words
    def render(progress,shadows=True,caption='LOADING MSCODE3.ELF'):
        dl=words.copy();dl[meta['fill_word']]=0x1c000010|((progress*2)<<12)
        for p in range(meta['text_passes']):
            for i,ch in enumerate(caption.ljust(LABEL_SLOTS)):
                dl[meta['text_word']+p*meta['text_stride']+i*2]=0x01000000|(FONT+ord(ch)*8)
        if not shadows:
            dl=[0x10000000 if w>>24==0x10 and w&255!=255 else w for w in dl]
        return Image.frombytes('RGB',(1024,768),model.Renderer(ram).render(dl))
    empty=render(0);half=render(184);full=render(368);without=render(184,False)
    assert ImageChops.difference(empty,full).getbbox() is not None
    diff=ImageChops.difference(half,without)
    assert diff.crop((900,BAR_Y-8,915,BAR_Y+49)).getbbox() is not None,'bar shadow missing'
    assert diff.crop((LABEL_X,LABEL_Y+24,LABEL_X+LABEL_PITCH*LABEL_SLOTS,LABEL_Y+31)).getbbox() is not None,'text shadow missing'
    assert half.getpixel((LABEL_X,LABEL_Y+3))==(255,255,255),'label is not opaque white'
    assert half.getpixel((LABEL_X-2,LABEL_Y+3))==(0,0,0),'label has no opaque black outline'
    ratios=[]
    for x in range(160,880,16):
        base=sum(without.getpixel((x,BAR_Y+38)));dark=sum(half.getpixel((x,BAR_Y+38)))
        if base>60:ratios.append(dark/base)
    assert ratios and max(ratios)<0.3,'bar shadow is too faint below the frame'
    colors=struct.unpack('<256I',ram[PALETTE:PALETTE+1024])
    # The bottom row comes from painted artwork instead of the old black footer.
    for x in (32,64,256,512,768,992):
        index=ram[(767*ART_STEP_Y//256)*1024+x];color=colors[index]
        assert half.getpixel((x,767))==((color>>16)&255,(color>>8)&255,color&255)
    half.save(out/'loader-ft-50.png')
    half.resize((1280,720),Image.Resampling.LANCZOS).save(out/'loader-ft-16x9.png')
    report={'passed':True,'words':len(words),'art_inverse_y_q8':ART_STEP_Y,
            'vertical_scale':256/ART_STEP_Y,'display_preview':[1280,720],
            'bar_shadow':True,'text_shadow':True,'label_contrast':'opaque white / opaque black outline',
            'bar_shadow_brightness_ratio_max':max(ratios),
            'caption':'LOADING MSCODE3.ELF','source_sha256':hashlib.sha256((ROOT/'assets/loader/metal-slug-loader-source.png').read_bytes()).hexdigest(),
            'scope':'primary FT812 model; real display stretching must be checked on monitor'}
    (out/'visual-check.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))


if __name__=='__main__':main()
