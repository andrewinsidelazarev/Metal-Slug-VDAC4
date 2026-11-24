"""Build and verify an offline HQ reference through the real FT812 model."""
import importlib.util
import json
import struct
import sys
import numpy as np
from PIL import Image,ImageChops
from hq_scaler import upscale,ARCHIVE_SHA256
from prepare_roms import ROOT


def main():
    out=ROOT/'build/hq-reference';out.mkdir(exist_ok=True)
    model_path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('hq_reference_model',model_path)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    report=[]
    for frame in (950,1500,2000):
        path=ROOT/f'build/gpu-host/frame-{frame}.argb'
        native=Image.frombytes('RGBA',(320,224),path.read_bytes(),'raw','BGRA')
        logical=upscale(native).convert('RGB');logical.save(out/f'frame-{frame}-640x480.png')
        # Opaque background/reference transport: RGB565 retains the source's
        # five-bit channels; the real game retains separate alpha layers.
        rgb=np.asarray(logical,dtype=np.uint32)
        r=(rgb[:,:,0]*31+127)//255;g=(rgb[:,:,1]*63+127)//255;b=(rgb[:,:,2]*31+127)//255
        packed=((r<<11)|(g<<5)|b).astype('<u2').tobytes()
        ram=packed+bytes(3*1024*1024-len(packed))
        dl=[0x02000000,0x26000007,0x04ffffff,0x100000ff,0x2000000f,0x0b000014,
            0x05000000,0x01000000,0x07000000|(7<<19)|((1280&1023)<<9)|480,
            0x28000004,0x29000009,0x08000100,0x150000a0,0x16000000,
            0x17000050,0x18000000,0x190000a0,0x1a000050,0x1f000001,0x40000000,0x21000000,0]
        actual=Image.frombytes('RGB',(1024,768),model.Renderer(ram).render(dl))
        # Use the probed FT812 expansion table, also used by the actual RTL.
        ex5=np.asarray(model.EXPAND[5],dtype='uint8');ex6=np.asarray(model.EXPAND[6],dtype='uint8')
        rgb565=np.stack((ex5[r],ex6[g],ex5[b]),axis=2)
        expected=Image.fromarray(rgb565).resize((1024,768),Image.Resampling.NEAREST)
        bounds=ImageChops.difference(actual,expected).getbbox()
        actual.save(out/f'frame-{frame}-1024x768.png')
        if bounds:expected.save(out/f'expected-{frame}.png')
        report.append({'frame':frame,'passed':bounds is None,'difference_bounds':bounds,'dl_words':len(dl),'bitmap_draws':1})
        print(report[-1],flush=True)
    data={'passed':all(r['passed'] for r in report),'offline':'xBRZ 1.9 x6 -> Pillow Lanczos 640x480',
          'online':'FT812 nearest 8/5; A=E=160, C=F=80 pixel-center correction','reference_archive_sha256':ARCHIVE_SHA256,
          'scope':'offline image/reference transport; not the streaming game renderer','frames':report}
    (out/'report.json').write_text(json.dumps(data,indent=2)+'\n')
    if not data['passed']:raise SystemExit('FT812 1.6 scaling differs from continuous image reference')


if __name__=='__main__':main()
