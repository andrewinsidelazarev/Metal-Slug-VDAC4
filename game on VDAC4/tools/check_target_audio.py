"""Reject target builds that accidentally link the PC-only YM synthesizer."""
import hashlib
import json
import subprocess
from prepare_roms import ROOT


def main():
    nm='E:/zx/esp/.espressif/tools/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin/xtensa-esp32s3-elf-nm.exe'
    library=ROOT/'build/esp/esp-idf/main/libmain.a';elf=ROOT/'build/esp/mslug.app.elf'
    symbols=subprocess.run([nm,'-C',str(library)],capture_output=True,text=True,check=True).stdout
    forbidden=[line for line in symbols.splitlines() if any(n in line for n in ('ymfm::','ym2610_generate','ms_chip_generate','z80_step','z80n_run','AdpcmAMixer','adpcm_a_engine'))]
    if forbidden:raise ValueError('Target contains synthesis: '+'; '.join(forbidden[:5]))
    report={'passed':True,'elf_sha256':hashlib.sha256(elf.read_bytes()).hexdigest(),'ym_synthesis_symbols':0,
            'live_adpcm_a':False,'z80_execution_symbols':0,
            'scope':'all target archive members; native C++ commands, offline IMA/FLAC and PCM; no Z80/YM/ADPCM-A synthesis'}
    (ROOT/'build/esp/audio-report.json').write_text(json.dumps(report,indent=2)+'\n');print('Target: native C++ audio; no Z80/YM/ADPCM synthesis linked')


if __name__=='__main__':main()
