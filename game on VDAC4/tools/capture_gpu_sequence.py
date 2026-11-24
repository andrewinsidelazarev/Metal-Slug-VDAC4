"""Запускает renderer непрерывно и связывает снимки с исходниками и EXE."""
import argparse,hashlib,json,os,subprocess
from pathlib import Path
from prepare_roms import ROOT
from check_video_sequence import implementation

def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--output',type=Path,required=True)
    p.add_argument('--format',type=int,choices=(15,16),required=True);a=p.parse_args();a.output.mkdir(parents=True,exist_ok=True)
    binary=ROOT/'build/native/Release/mslug_hq_host.exe';impl=implementation();binary_sha=sha(binary)
    env=os.environ.copy();env.update(MS_GPU_DUMP=str(a.output),MS_GPU_SEQUENCE='900:18999',MS_GPU_CAPTURE='950,1500,2000,3000,12000,14982',MS_GPU_PALETTE_FORMAT=str(a.format))
    for k in ('MS_GPU_PEAK_CHECK','MS_GPU_REPEAT_CHECK','MS_GPU_STRIDE','MS_COMPONENT_DUMP'):env.pop(k,None)
    log=a.output/'sequence.log'
    with log.open('w') as f:result=subprocess.run([str(binary),'--headless','--rom-path','build/roms','--frames','19000','--input','third_party/metalslug/tests/play_long.txt'],cwd=ROOT,env=env,stdout=f,stderr=subprocess.STDOUT)
    if result.returncode or impl!=implementation() or binary_sha!=sha(binary):raise RuntimeError('Capture failed or implementation changed; rebuild and repeat')
    report={'implementation_sha256':impl,'host_executable_sha256':binary_sha,'dat_sha256':sha(ROOT/'build/assets/MSLUG.DAT'),
            'palette_format':a.format,'first':900,'last':18999,'frames':18100,'sequence_log_sha256':sha(log)}
    (a.output/'capture.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))

if __name__=='__main__':main()
