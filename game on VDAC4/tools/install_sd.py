"""Copy a completed package to the user's card, verifying every byte read back."""
import argparse
from datetime import datetime,timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
from prepare_roms import ROOT


def sha(path):return hashlib.file_digest(path.open('rb'),'sha256').hexdigest()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--destination',type=Path,default=Path('H:/games/VDAC4/Metal Slug'))
    args=parser.parse_args();target=args.destination.resolve()
    if not Path(target.anchor).is_dir():raise SystemExit(f'Card is not mounted: {target.anchor}')
    local=ROOT/'dist/GAMES/VDAC4/Metal Slug';report=json.loads((local/'BUILD.json').read_text())
    for name,row in report['files'].items():
        if Path(name).name!=name or sha(local/name)!=row['sha256'] or (local/name).stat().st_size!=row['bytes']:
            raise ValueError(f'Invalid local package: {name}')
    target.mkdir(parents=True,exist_ok=True);written=[];verified=[]
    files=list(report['files'])+['README.txt','THIRD_PARTY.md']
    files += [p.relative_to(local).as_posix() for p in (local/'licenses').iterdir() if p.is_file()]
    files += ['BUILD.json'] # Publish the manifest after the executable/data pair.
    for name in files:
        source=local/name;dest=target/name;dest.parent.mkdir(exist_ok=True)
        if target not in dest.resolve().parents:raise ValueError('Destination escaped the card directory')
        expected=sha(source)
        if not dest.exists() or sha(dest)!=expected:
            temporary=dest.with_name(dest.name+'.codex-new')
            shutil.copyfile(source,temporary)
            if sha(temporary)!=expected:raise ValueError(f'Card staging readback failed: {name}')
            os.replace(temporary,dest);written.append(name)
        if sha(dest)!=expected:raise ValueError(f'Card final readback failed: {name}')
        verified.append(name);print(f'{name}: SHA256 verified',flush=True)
    old=target/'MSLUG.SPG'
    if old.is_file():old.unlink()
    result={'status':'delivered_and_readback_verified','build':report['build_id'],'transport':'card',
            'destination':str(target),'verified_at':datetime.now(timezone.utc).isoformat(),'writes':written,'files':verified}
    (ROOT/'build/delivery_status.json').write_text(json.dumps(result,indent=2)+'\n')


if __name__=='__main__':main()
