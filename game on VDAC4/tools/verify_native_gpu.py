"""Render native-renderer display lists with the VDAC4 FT model; compare with a nearest stretch of the reference frame."""
import argparse,importlib.util,json,struct,sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from PIL import Image,ImageChops
ROOT=Path(__file__).resolve().parents[1]
MODEL=Path('E:/zx/Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py')
FOLDER=ROOT/'build/gpu-native'

def expected_image(native):
    src=native.convert('RGB').load();out=Image.new('RGB',(1024,768));dst=out.load()
    us=[((76*sx+38)>>8)+8 for sx in range(1024)]
    for sy in range(768):
        v=(75*(sy-2)+37)>>8
        inside=0<=v<=223
        v=min(max(v,0),223)
        for sx in range(1024):dst[sx,sy]=src[us[sx],v]
    return out

def check(frame):
    spec=importlib.util.spec_from_file_location('vdac4_ft_reference',MODEL)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    prefix=FOLDER/f'frame-{frame}'
    ram=prefix.with_suffix('.ramg').read_bytes();raw=prefix.with_suffix('.dl').read_bytes()
    dl=list(struct.unpack(f'<{len(raw)//4}I',raw))
    result=Image.frombytes('RGB',(1024,768),model.Renderer(ram).render(dl));result.save(prefix.with_suffix('.png'))
    native=Image.frombytes('RGBA',(320,224),prefix.with_suffix('.argb').read_bytes(),'raw','BGRA')
    expected=expected_image(native)
    # Строки 0,1 и 767 лежат вне исходных 224 строк: там остаётся цвет подложки.
    box=ImageChops.difference(result.crop((0,2,1024,767)),expected.crop((0,2,1024,767))).getbbox()
    if box:expected.save(FOLDER/f'expected-{frame}.png');ImageChops.difference(result,expected).save(FOLDER/f'diff-{frame}.png')
    report={'frame':frame,'passed':box is None,'difference_bounds':box,'dl_words':len(dl)}
    print(json.dumps(report),flush=True);return report

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--frames',nargs='+',type=int,default=[256,257,720,950,1500,2000,3000,12000])
    parser.add_argument('--jobs',type=int,default=4);args=parser.parse_args()
    with ProcessPoolExecutor(max_workers=args.jobs) as pool:reports=list(pool.map(check,args.frames))
    passed=all(r['passed'] for r in reports)
    (FOLDER/'report.json').write_text(json.dumps({'passed':passed,'frames':reports,'model':str(MODEL)},indent=2)+'\n',encoding='utf-8')
    if not passed:raise SystemExit('FT812 output differs from the stretched reference')

if __name__=='__main__':main()
