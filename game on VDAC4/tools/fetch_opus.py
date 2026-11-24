"""Prepare the pinned Xiph.Org audio libraries for the two local builds."""
import hashlib
import json
from pathlib import Path
import tarfile
from urllib.request import urlopen

from prepare_roms import ROOT


def prepare(library, pin):
    folder = ROOT / 'build/vendor'
    folder.mkdir(parents=True, exist_ok=True)
    name = library + '-' + pin['version']
    archive = folder / (name + '.tar.gz')
    target = folder / name
    verified = target / '.verified'
    if verified.is_file() and verified.read_text().strip() == pin['sha256']:
        return
    if not archive.exists():
        with urlopen(pin['url'], timeout=60) as download:
            data = download.read()
        if hashlib.sha256(data).hexdigest() != pin['sha256']:
            raise ValueError(f'{name} release digest mismatch')
        archive.write_bytes(data)
    with archive.open('rb') as stream:
        if hashlib.file_digest(stream, 'sha256').hexdigest() != pin['sha256']:
            raise ValueError(f'Cached {name} archive digest mismatch')
    with tarfile.open(archive, 'r:gz') as release:
        release.extractall(folder, filter='data')
    verified.write_text(pin['sha256'] + '\n')
    print('Prepared ' + name)


def main():
    pins = json.loads((ROOT / 'sources.lock.json').read_text())
    for library in ('opus', 'opusfile', 'libogg', 'speexdsp'):
        prepare(library, pins[library])


if __name__ == '__main__':
    main()
