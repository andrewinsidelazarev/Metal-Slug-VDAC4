"""Union attract/gameplay misses; later profiles must not erase earlier coverage."""
import subprocess
from prepare_roms import ROOT
from make_autoplay_input import main as autoplay_input


def main():
    output=ROOT/'build/entries.txt'
    entries={int(n,16) for n in output.read_text().split()}
    autoplay_input()
    for name,frames,extra in [('attract',30000,[]),('gameplay',19000,['--input','third_party/metalslug/tests/play_long.txt']),
                              ('autoplay',120000,['--input','build/autoplay-right.txt'])]:
        misses=ROOT/f'build/entries-{name}.txt'
        subprocess.run([str(ROOT/'build/native/Release/mslug_host.exe'),'--headless','--rom-path','build/roms','--frames',str(frames),*extra,'--dump-misses',str(misses)],cwd=ROOT,check=True)
        entries.update(int(n,16) for n in misses.read_text().split())
    output.write_text(''.join(f'{n:06X}\n' for n in sorted(entries)),encoding='ascii')
    print(f'Preserved union of {len(entries)} native entry points')


if __name__=='__main__':main()
