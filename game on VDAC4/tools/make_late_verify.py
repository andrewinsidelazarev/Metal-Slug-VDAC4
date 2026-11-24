"""Use upstream Musashi bus/CPU replay for the newly profiled ROM pages."""
from prepare_roms import ROOT

def main():
    source=(ROOT/'third_party/metalslug/neogeorecomp/src/exec.c').read_text()
    old='if (s_verify) run_verified(fn);'
    if source.count(old)!=1:raise RuntimeError('Review upstream verification hook')
    source=source.replace(old,'if (s_verify && ((CPU.pc & 0xfff000u)==0x074000u || (CPU.pc & 0xfff000u)==0x091000u)) run_verified(fn);')
    path=ROOT/'build/target_runtime/verify_late_exec.c'
    path.parent.mkdir(exist_ok=True,parents=True)
    path.write_text(source)

if __name__=='__main__':main()
