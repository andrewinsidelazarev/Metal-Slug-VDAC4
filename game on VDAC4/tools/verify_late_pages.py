"""Independent Musashi replay of the two newly profiled native ROM pages."""
import argparse,hashlib,json,re,subprocess
from prepare_roms import ROOT
from make_autoplay_input import main as autoplay_input

def implementation():
    paths=sorted((ROOT/'build/native/generated').glob('recomp_[0-9][0-9].c'))
    paths += [ROOT/'build/native/generated/recomp_common.h',ROOT/'build/target_runtime/verify_late_exec.c',
              ROOT/'third_party/metalslug/neogeorecomp/src/exec.c',ROOT/'tools/make_late_verify.py']
    return hashlib.sha256(b''.join(p.read_bytes() for p in paths)).hexdigest()

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--report-only',action='store_true');args=parser.parse_args()
    autoplay_input();binary=ROOT/'build/native/Release/mslug_late_verify.exe';log=ROOT/'build/overnight-late-musashi-verify.log'
    if not args.report_only:
        with log.open('w') as out:
            subprocess.run([str(binary),'--headless','--rom-path','build/roms','--frames','120000',
                            '--input','build/autoplay-right.txt','--verify'],cwd=ROOT,stdout=out,stderr=subprocess.STDOUT,check=True,timeout=900)
    output=log.read_text();checked=re.findall(r'\[verify\] (\d+) blocks checked, (\d+) mismatches',output)
    counts=re.findall(r'native blocks (\d+), interpreted instructions (\d+), (\d+) uncovered entry points',output)
    passed=len(checked)==1 and int(checked[0][0])>0 and checked[0][1]=='0' and counts==[('325016722','0','0')]
    report={'passed':passed,'frames':120000,'rom_pages':['074000','091000'],'blocks_checked':int(checked[0][0]) if checked else 0,
            'implementation_sha256':implementation(),'executable_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),
            'input_sha256':hashlib.sha256((ROOT/'build/autoplay-right.txt').read_bytes()).hexdigest(),
            'scope':'upstream Musashi independent register/CCR/PC and bus replay of the new ROM pages; cycle estimates are not compared by this verifier'}
    (ROOT/'build/late-pages-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not passed:raise SystemExit(1)

if __name__=='__main__':main()
