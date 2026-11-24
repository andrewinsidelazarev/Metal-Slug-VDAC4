"""Check the native sound replacement against the original M1 protocol in C++."""
import hashlib,json,re
from pathlib import Path
from prepare_roms import ROOT

def implementation():
    paths=sorted(p for d in ('cpp','build/cpp') for p in (ROOT/d).rglob('*') if p.suffix in ('.cpp','.h','.c'))
    return hashlib.sha256(b''.join(p.relative_to(ROOT).as_posix().encode()+b'\0'+p.read_bytes() for p in paths)).hexdigest()

def main():
    folder=ROOT/'build/optimization-20261116';cases=[]
    for suffix,frames,script in (('verified',19000,'third_party/metalslug/tests/play_long.txt'),('autoplay',120000,'build/autoplay-right.txt')):
        left=folder/f'cpp-native-{suffix}.frames';right=folder/f'cpp-reference-{suffix}.frames'
        a=left.read_bytes();b=right.read_bytes()
        count=len(re.findall(rb'^\d+ [0-9a-f]{12} [0-9a-f]{12}\r?$',a,re.M))
        rows={'case':suffix,'frames':count,'expected':frames,'passed':count==frames and a==b,
              'input_sha256':hashlib.sha256((ROOT/script).read_bytes()).hexdigest(),
              'native_sha256':hashlib.sha256(a).hexdigest(),'reference_sha256':hashlib.sha256(b).hexdigest()}
        cases.append(rows)
    report={'passed':all(r['passed'] for r in cases),'cases':cases,'implementation_sha256':implementation(),
            'scope':'C++ game RAM/VRAM per frame, native commands versus original M1 execution on PC; gameplay plus restart/continue; host FPS is not Evo FPS'}
    (folder/'cpp-audio-frames.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8');print(json.dumps(report,indent=2))
    if not report['passed']:raise SystemExit(1)
if __name__=='__main__':main()
