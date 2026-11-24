"""Время растеризации и задержка swap в RTL, отдельно от CPU ESP и SD."""
import argparse,hashlib,json,os,re,struct,subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from prepare_roms import ROOT

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--input',type=Path,default=ROOT/'build/gpu-components')
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--frames',type=int,nargs='+',default=[950,1500,2000,3000,12000])
    p.add_argument('--model',type=Path,default=ROOT/'build/ft-perf/model/ft_slot1.exe')
    p.add_argument('--swap',type=int,choices=(1,2),default=2)
    p.add_argument('--seconds',type=float,default=.24)
    a=p.parse_args();a.output.mkdir(parents=True,exist_ok=True)
    def run(frame):
        src=a.input/f'frame-{frame}';raw=src.with_suffix('.dl').read_bytes();words=[w[0] for w in struct.iter_unpack('<I',raw)]
        n=words.index(0)+1;raw=raw[:n*4];record=struct.pack('<5I',0,0,0,0,n)+raw
        trace=a.output/f'frame-{frame}.vtr';trace.write_bytes(b'VTR1'+struct.pack('<I',2)+record+record)
        env=os.environ.copy();env['VDAC_TEST_HOST_HZ']='59.1856';env['MS_TEST_SWAP']=str(a.swap)
        command=[str(a.model),'--trace',str(trace),'--ramg',str(src.with_suffix('.ramg')),'--seconds',str(a.seconds),'--loop','--fixed-dl','--no-skip']
        result=subprocess.run(command,cwd=ROOT,env=env,capture_output=True,check=True,timeout=240)
        log=result.stdout.decode('utf-8',errors='replace');(a.output/f'frame-{frame}.log').write_text(log,encoding='utf-8')
        m=re.search(r'STEADY frames=(\d+) mean_ms=([\d.]+) min_ms=([\d.]+) max_ms=([\d.]+)',log)
        if not m:raise RuntimeError('Insufficient complete RTL frames: '+str(trace))
        maximum=float(m[4]);row={'frame':frame,'samples':int(m[1]),'gpu_mean_ms':float(m[2]),'gpu_max_ms':maximum,
            'gpu_only_fps_ceiling':1000/maximum,'within_60hz_20_percent_budget':maximum<=1000/60*.8,
            'dl_words':n,'ramg_sha256':hashlib.sha256(src.with_suffix('.ramg').read_bytes()).hexdigest(),
            'dl_sha256':hashlib.sha256(raw).hexdigest()}
        print(json.dumps(row),flush=True);return row
    with ThreadPoolExecutor(max_workers=2) as pool:rows=list(pool.map(run,a.frames))
    report={'model_sha256':hashlib.sha256(a.model.read_bytes()).hexdigest(),'swap_mode':a.swap,'cases':rows,
            'worst_gpu_ms':max(r['gpu_max_ms'] for r in rows),'gpu_budget_ms':1000/60*.8,
            'scope':'SLOT1 RTL raster and host swap only; CPU/SD work in VTR is zero; this is not whole-game FPS'}
    (a.output/'report.json').write_text(json.dumps(report,indent=2)+'\n')

if __name__=='__main__':main()
