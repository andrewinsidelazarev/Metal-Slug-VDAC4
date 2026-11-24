"""Ordinary controls for a longer restart/continue/native-coverage scenario."""
from prepare_roms import ROOT

def main():
    path=ROOT/'build/autoplay-right.txt'
    lines=['# Host-only coverage input; ordinary controls, no ROM/RAM patches.',
           '900 coin','1000 start','1300-119999 right']
    lines += [f'{f}-{f+2} a' for f in range(1300,119997,10)]
    lines += [f'{f}-{f+3} b' for f in range(1345,119995,120)]
    lines += [f'{f}-{f+2} c' for f in range(1500,119997,180)]
    lines += [f'{f}-{f+39} up' for f in range(1700,119960,240)]
    lines += [line for f in range(5000,119900,500) for line in (f'{f} coin',f'{f+10} start')]
    path.write_text('\n'.join(lines)+'\n')
    return path

if __name__=='__main__':print(main())
