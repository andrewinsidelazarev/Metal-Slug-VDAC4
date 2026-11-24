"""Быстрый проверочный backend R-Type; сначала сверяем с основной моделью."""
import ctypes as C,hashlib,shutil
from pathlib import Path
import numpy as np
from prepare_roms import ROOT

folder=ROOT/'build/ft-perf/model';folder.mkdir(parents=True,exist_ok=True)
source=ROOT.parent/'R-Type VDAC4/Build/FastFT/fast_ft.dll'
local=folder/'fast_ft.dll'
if not local.exists() or hashlib.sha256(local.read_bytes()).digest()!=hashlib.sha256(source.read_bytes()).digest():shutil.copy2(source,local)
dll=C.CDLL(str(local))
dll.rt_fast_render.argtypes=[C.c_void_p,C.c_uint,C.c_void_p,C.c_uint,C.c_void_p,C.c_void_p]

def render(ram,dl):
    memory=np.frombuffer(ram,dtype=np.uint8);words=np.frombuffer(dl,dtype='<u4');out=np.empty((768,1024,4),dtype=np.uint8)
    error=dll.rt_fast_render(memory.ctypes.data,len(memory),words.ctypes.data,len(words),None,out.ctypes.data)
    if error:raise RuntimeError(f'Unsupported fast backend operation {error:x}')
    return out[:,:,:3]

def validate():
    from PIL import Image
    checked=0
    for f in (256,257,720,950,1500,2000,3000,12000):
        stem=ROOT/f'build/ft-perf/baseline-343ab6ad/frame-{f}'
        actual=render(stem.with_suffix('.ramg').read_bytes(),stem.with_suffix('.dl').read_bytes())
        expected=np.asarray(Image.open(stem.with_suffix('.png')).convert('RGB'))
        if not np.array_equal(actual,expected):raise RuntimeError(f'Fast backend baseline mismatch {f}')
        checked+=1
    for f in range(28):
        stem=ROOT/f'build/palette-cache/cached-{f}'
        actual=render(stem.with_suffix('.ramg').read_bytes(),stem.with_suffix('.dl').read_bytes())
        expected=np.asarray(Image.open(ROOT/f'build/palette-cache/frame-{f}.png').convert('RGB'))
        if not np.array_equal(actual,expected):raise RuntimeError(f'Fast backend synthetic mismatch {f}')
        checked+=1
    return {'different_pixels':0,'frames':checked,'backend_sha256':hashlib.sha256(local.read_bytes()).hexdigest()}

if __name__=='__main__':print(validate())
