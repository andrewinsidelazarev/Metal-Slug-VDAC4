"""Prepare the complete HQ catalogue before packaging the HQ-only game."""
import hashlib
import json
import subprocess
import sys
from prepare_roms import ROOT
from hq_inputs import anchor_inputs,cell_inputs


def run(args):
    subprocess.run(list(map(str,args)),cwd=ROOT,check=True)


def main():
    folder=ROOT/'build/hq-catalog';folder.mkdir(parents=True,exist_ok=True)
    stamp=folder/'anchors.json'
    if not stamp.exists() or json.loads(stamp.read_text()).get('inputs')!=anchor_inputs() or not all((folder/n).exists() for n in ('sprites.anchors','fonts.anchors')):
        run([ROOT/'build/native/Release/mslug_hq_catalog.exe','--headless','--rom-path','build/roms','--frames','19000',
             '--input','third_party/metalslug/tests/play_long.txt'])
        stamp.write_text(json.dumps({'inputs':anchor_inputs()})+'\n')
    data=ROOT/'build/assets/MSLUGHQ.DAT';manifest=data.with_suffix('.json')
    if data.exists() and manifest.exists():
        report=json.loads(manifest.read_text())
        if report.get('complete') and report.get('input_sha256')==cell_inputs() and report['sha256']==hashlib.sha256(data.read_bytes()).hexdigest():
            print('Complete offline HQ catalogue is current')
            run([sys.executable,ROOT/'tools/build_component_atlases.py']);return
    run([sys.executable,ROOT/'tools/build_hq_cells.py'])
    run([sys.executable,ROOT/'tools/build_component_atlases.py'])


if __name__=='__main__':main()
