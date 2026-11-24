"""Compare direct DMA/resident programs with the independent CPU texture path."""
import argparse,hashlib,importlib.util,json,struct,sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from PIL import Image
from prepare_roms import ROOT

def check(job):
    frame,reference,actual=job
    path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('native_primary_ft',path)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    results=[];sources=[]
    for folder in (reference,actual):
        prefix=folder/f'frame-{frame}';ram=prefix.with_suffix('.ramg').read_bytes();raw=prefix.with_suffix('.dl').read_bytes()
        dl=struct.unpack(f'<{len(raw)//4}I',raw);assert len(dl)<=2048 and dl[-1]==0
        results.append(model.Renderer(ram).render(dl));sources.append({'ramg':hashlib.sha256(ram).hexdigest(),'dl':hashlib.sha256(raw).hexdigest()})
    a,b=map(memoryview,results);different=sum(a[i:i+3]!=b[i:i+3] for i in range(0,len(a),3))
    Image.frombytes('RGB',(1024,768),bytes(b)).save(actual/f'frame-{frame}.png')
    return {'frame':frame,'different_pixels':different,'image_sha256':hashlib.sha256(b).hexdigest(),'sources':sources}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--reference',type=Path,required=True);p.add_argument('--actual',type=Path,required=True)
    p.add_argument('--frames',nargs='+',type=int,default=[950,1500,2000,3000,12000,14982]);a=p.parse_args()
    with ProcessPoolExecutor(max_workers=2) as pool:rows=list(pool.map(check,[(n,a.reference,a.actual) for n in a.frames]))
    report={'passed':all(r['different_pixels']==0 for r in rows),'cases':rows,'scope':'primary FT/SLOT1 renderer, actual DL and RAM_G; CPU-built forms versus ready forms/direct Evo DMA and resident object programs; no timing claim'}
    (a.actual/'pixel-report.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)
if __name__=='__main__':main()
