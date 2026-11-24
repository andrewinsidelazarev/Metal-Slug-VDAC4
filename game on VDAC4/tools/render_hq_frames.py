"""Render actual streaming HQ lists with the primary SLOT1/FT reference model."""
from concurrent.futures import ProcessPoolExecutor
import hashlib
import importlib.util
import json
import re
import struct
import sys
from PIL import Image
from prepare_roms import ROOT


def render(frame):
    prefix=ROOT/f'build/gpu-components/frame-{frame}'
    path=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('hq_game_ft',path)
    model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    data=prefix.with_suffix('.dl').read_bytes();dl=struct.unpack(f'<{len(data)//4}I',data)
    if len(dl)>2048 or dl[-1]!=0:raise ValueError('Invalid display list')
    vertical=[w&0x1ffff for w in dl if w>>24==0x19]
    horizontal=[w&0x1ffff for w in dl if w>>24==0x15]
    if (horizontal,vertical) not in (([0,152],[160,160]),([0,152],[160]),([152],[160])):raise ValueError('Unexpected active viewport/HQ transform')
    result=Image.frombytes('RGB',(1024,768),model.Renderer(prefix.with_suffix('.ramg').read_bytes()).render(dl))
    result.save(prefix.with_suffix('.png'))
    return {'frame':frame,'dl_words':len(dl),'image_sha256':hashlib.sha256(result.tobytes()).hexdigest()}


def main():
    frames=[256,257,720,950,1500,2000,3000,12000]
    with ProcessPoolExecutor(max_workers=2) as pool:rows=list(pool.map(render,frames))
    text=(ROOT/'build/components-final-gpu.log').read_text()
    retained=list(map(int,re.findall(r'\[atlas\] frame (\d+) retained hits=\d+ bytes=0',text)))
    report={'passed':[n for n in retained if n in frames]==frames,'dat_sha256':hashlib.sha256((ROOT/'build/assets/MSLUG.DAT').read_bytes()).hexdigest(),
            'frames':rows,'repeat_texture_upload_bytes':0,
            'active_viewport':[16,0,624,480],
            'scope':'SLOT1 object programs expanded from RAM_G and checked against original DL words; actual HQ game lists rendered by primary FT model; no ESP timing claim'}
    (ROOT/'build/gpu-components/report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)


if __name__=='__main__':main()
