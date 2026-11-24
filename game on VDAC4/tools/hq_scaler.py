"""The verified, build-time-only R-Type VDAC2 xBRZ6 -> Lanczos pipeline."""
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
from functools import lru_cache
from PIL import Image

REFERENCE=Path('E:/zx/R-Type VDAC2/Build/Tools/xbrz-1.9')
ARCHIVE_SHA256='b2dff73b3abd24a18a7cde78d5ff5ed8f0922296dce6ed734dce2264cd0a0fc9'


@lru_cache(maxsize=1)
def helper():
    # Never call the reference project's build_helper(): that can modify its
    # checkout. Its existing CLI is a read-only, hash-verified build dependency.
    manifest=json.loads((REFERENCE/'build_manifest.json').read_text(encoding='utf-8'))
    exe=REFERENCE/'xbrz_cli.exe'
    for path,expected in ((REFERENCE/'xBRZ_1.9.zip',ARCHIVE_SHA256),(exe,manifest['executable_sha256'])):
        if hashlib.sha256(path.read_bytes()).hexdigest()!=expected:raise RuntimeError(f'xBRZ dependency changed: {path}')
    return exe


def expand(image,factor=6):
    source=image.convert('RGBA');width,height=source.size
    with tempfile.TemporaryDirectory(prefix='mslug-hq-') as name:
        folder=Path(name);input=folder/'input.bgra';output=folder/'output.bgra'
        input.write_bytes(source.tobytes('raw','BGRA'))
        opaque=source.getchannel('A').getextrema()==(255,255)
        subprocess.run([str(helper()),str(input),str(width),str(height),str(factor),'rgb' if opaque else 'argb',str(output)],check=True,capture_output=True)
        return Image.frombytes('RGBA',(width*factor,height*factor),output.read_bytes(),'raw','BGRA')


def upscale(image,target=(640,480)):
    return expand(image,6).resize(target,Image.Resampling.LANCZOS)
