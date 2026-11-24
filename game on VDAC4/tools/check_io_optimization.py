"""Bind bounded-I/O and RAM_G allocator regression checks to current sources."""
import hashlib,json,subprocess
from prepare_roms import ROOT

def implementation():
    paths=('src/async_assets.cpp','include/async_assets.h','src/vdac4_asset_worker.cpp',
           'src/file_channel.cpp','include/file_channel.h','src/ft_texture_cache.cpp','include/ft_texture_cache.h',
           'target/esp/main/audio.cpp','target/esp/main/game.cpp','target/esp/main/gpu.cpp',
           'launcher/fastread.asm','launcher/prefetch.asm','host/ft_bridge.cpp',
           'src/ft_native_video.cpp','include/ft_native_video.h','src/native_graphics.cpp','include/native_graphics.h',
           'src/ft_video.cpp','src/ft_commands.cpp','src/video_plan.cpp')
    return hashlib.sha256(b''.join(p.encode()+b'\0'+(ROOT/p).read_bytes() for p in paths)).hexdigest()

def main():
    folder=ROOT/'build/io-optimization-20261116';folder.mkdir(exist_ok=True)
    cases=[]
    for name,args in (('async_assets_old_read_ahead_test',['--expect-old-overread']),('async_assets_test',[]),('file_channel_test',[]),('ft_texture_cache_test',[])):
        binary=ROOT/f'build/native/Release/{name}.exe'
        r=subprocess.run([str(binary),*args],cwd=ROOT,capture_output=True,text=True,timeout=60)
        (folder/f'{name}.log').write_text(r.stdout+r.stderr,encoding='utf-8')
        cases.append({'name':name,'passed':r.returncode==0,'executable_sha256':hashlib.sha256(binary.read_bytes()).hexdigest()})
        print(r.stdout+r.stderr)
    report={'passed':all(c['passed'] for c in cases),'implementation_sha256':implementation(),'cases':cases,
            'scope':'real shared asset cache and RAM_G allocator; bounded read-ahead, ready-data reuse, generation protection and protocol tests; no hardware timing claim'}
    (folder/'unit-report.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
    if not report['passed']:raise SystemExit(1)
if __name__=='__main__':main()
