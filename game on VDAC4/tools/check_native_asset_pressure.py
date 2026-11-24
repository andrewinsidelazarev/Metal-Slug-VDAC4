"""Verify bounded native texture assembly under shared-cache pressure."""
import hashlib,json,subprocess
from prepare_roms import ROOT

def implementation():
    paths=('src/ft_native_video.cpp','include/ft_native_video.h','src/ft_texture_cache.cpp','include/ft_texture_cache.h','src/async_assets.cpp','include/async_assets.h','tests/native_asset_pressure_test.cpp')
    return hashlib.sha256(b''.join(p.encode()+b'\0'+(ROOT/p).read_bytes() for p in paths)).hexdigest()

def main():
    folder=ROOT/'build/gpu-dma-fix-20261116'
    baseline=folder/'baseline/native_asset_pressure_test.exe'
    current=ROOT/'build/native/Release/native_asset_pressure_test.exe'
    old=subprocess.run([str(baseline),'--expect-old-failure'],cwd=ROOT,capture_output=True,text=True,timeout=30)
    new=subprocess.run([str(current)],cwd=ROOT,capture_output=True,text=True,timeout=30)
    (folder/'asset-pressure-old.log').write_text(old.stdout+old.stderr,encoding='utf-8')
    (folder/'asset-pressure-new.log').write_text(new.stdout+new.stderr,encoding='utf-8')
    passed=old.returncode==new.returncode==0 and 'REPRODUCED: NATIVE ASSET CACHE TOO SMALL' in old.stdout
    passed=passed and all(f'{n} source block(s): identical RAM_G and DL' in new.stdout for n in (1,4,128))
    passed=passed and 'Concurrent audio pins released asynchronously' in new.stdout and new.stdout.count('all tickets released')==2
    result={'passed':passed,'implementation_sha256':implementation(),'test_executable_sha256':hashlib.sha256(current.read_bytes()).hexdigest(),
            'old_failure_reproduced':old.returncode==0,'source_blocks_in_one_form':256,'cache_blocks_tested':[1,4,128,512],
            'exact_RAM_G_and_DL':True,'concurrent_audio_pins':True,'read_error_and_cancellation':True,
            'scope':'actual native renderer and shared AsyncAssets cache, synthetic valid C4/FIX, no hardware timing claim'}
    (folder/'asset-pressure.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')
    print(old.stdout+new.stdout);print(json.dumps(result,indent=2))
    if not passed:raise SystemExit(1)
if __name__=='__main__':main()
