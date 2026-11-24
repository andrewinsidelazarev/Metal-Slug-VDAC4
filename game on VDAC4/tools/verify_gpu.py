"""Render emitted FT812 lists with the VDAC4 reference model and compare every pixel."""
import argparse
from concurrent.futures import ProcessPoolExecutor
import importlib.util
import json
from pathlib import Path
import struct
import sys
from PIL import Image,ImageChops
from prepare_roms import ROOT
MODEL=Path('E:/zx/Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py')


def check(frame):
    spec=importlib.util.spec_from_file_location('vdac4_ft_reference',MODEL)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    folder=ROOT/'build/gpu-host';prefix=folder/f'frame-{frame}'
    ram=prefix.with_suffix('.ramg').read_bytes();raw=prefix.with_suffix('.dl').read_bytes()
    dl=list(struct.unpack(f'<{len(raw)//4}I',raw))
    result=Image.frombytes('RGB',(1024,768),model.Renderer(ram).render(dl))
    result.save(prefix.with_suffix('.png'))
    native=Image.frombytes('RGBA',(320,224),prefix.with_suffix('.argb').read_bytes(),'raw','BGRA')
    expected=Image.new('RGB',(1024,768));expected.paste(native.convert('RGB').resize((960,672),Image.Resampling.NEAREST),(32,48))
    diff=ImageChops.difference(result,expected);box=diff.getbbox()
    if box:
        expected.save(folder/f'expected-{frame}.png');diff.save(folder/f'diff-{frame}.png')
    report={'frame':frame,'passed':box is None,'difference_bounds':box,'dl_words':len(dl)}
    print(json.dumps(report),flush=True);return report


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--frames',nargs='+',type=int,default=[256,720,950,1500,2000,3000])
    parser.add_argument('--jobs',type=int,default=2);args=parser.parse_args()
    with ProcessPoolExecutor(max_workers=args.jobs) as pool: reports=list(pool.map(check,args.frames))
    passed=all(row['passed'] for row in reports)
    (ROOT/'build/gpu-host/report.json').write_text(json.dumps({'passed':passed,'frames':reports,'model':str(MODEL)},indent=2)+'\n',encoding='utf-8')
    if not passed:raise SystemExit('FT812 output differs from the reference')


if __name__=='__main__':main()
