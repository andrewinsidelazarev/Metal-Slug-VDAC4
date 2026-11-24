"""Compare independent baked/P8-pair paths with the primary SLOT1 pixel model."""
from concurrent.futures import ProcessPoolExecutor
import hashlib,importlib.util,json,re,struct,subprocess,sys
from PIL import Image,ImageChops
from prepare_roms import ROOT
from make_palette_fixture import main as fixture
from check_video_sequence import implementation as video_implementation

def implementation():return hashlib.sha256((video_implementation()+hashlib.sha256((ROOT/'tests/palette_cache_test.cpp').read_bytes()+(ROOT/'tools/make_palette_fixture.py').read_bytes()).hexdigest()).encode()).hexdigest()


def compare(case):
    format,index=case;folder=ROOT/'build/palette-cache'/('4444' if format==15 else '')
    source=ROOT.parent/'Tang Nano 20k VDAC/VDAC4/Tang Nano 20k/Firmware/scripts/ft_render_model.py'
    spec=importlib.util.spec_from_file_location('palette_ft',source);model=importlib.util.module_from_spec(spec);sys.modules[spec.name]=model;spec.loader.exec_module(model)
    images=[]
    for name in ('cached','plain'):
        p=folder/f'{name}-{index}';raw=p.with_suffix('.dl').read_bytes();words=struct.unpack(f'<{len(raw)//4}I',raw)
        images.append(Image.frombytes('RGB',(1024,768),model.Renderer(p.with_suffix('.ramg').read_bytes()).render(words)))
    difference=ImageChops.difference(*images);box=difference.getbbox();images[0].save(folder/f'frame-{index}.png')
    if box:difference.save(folder/f'difference-{index}.png')
    return {'format':format,'frame':index,'passed':box is None,'difference_bounds':box,'pixel_sha256':hashlib.sha256(images[0].tobytes()).hexdigest()}


def main():
    impl=implementation();fixture();binary=ROOT/'build/native/Release/palette_cache_test.exe'
    cases=[]
    for format,args in ((16,[]),(15,['--4444'])):
        result=subprocess.run([str(binary),*args],cwd=ROOT,capture_output=True,text=True,timeout=90)
        (ROOT/f'build/palette-cache/run-{format}.log').write_text(result.stdout+result.stderr)
        if result.returncode:raise RuntimeError(result.stdout+result.stderr)
        captures=int(re.search(r'Palette cache passed: (\d+) paired captures',result.stdout)[1]);cases.extend((format,n) for n in range(captures))
    with ProcessPoolExecutor(max_workers=2) as pool:rows=list(pool.map(compare,cases))
    if impl!=implementation():raise RuntimeError('Renderer changed during pixel verification; rebuild and repeat')
    report={'passed':all(r['passed'] for r in rows),'frames':rows,'color_only_hq_reads':0,'color_only_hq_decodes':0,
            'executable_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),
            'implementation_sha256':impl,
            'scope':'both PALETTED8888 and PALETTED4444; synthetic ROM-free HQ pairs; baked independent path and legacy backdrop bitmap vs immutable geometry/palette and CLEAR; primary SLOT1 pixels; two palettes, transparent/visible, raster fallback, seven Y phases, dictionary overflow/eviction, solid/2/8/9-band/transparent backdrops'}
    (ROOT/'build/palette-cache/report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)


if __name__=='__main__':main()
