"""Заливка C++-версии Metal Slug на SD-карту VDAC4 по FTP.

Пишет только изменившиеся исполняемые файлы: _MSLUG.SPG (загрузчик),
MSLUG.ELF (приложение) и MSCODE0..3.ELF (модули кода игры). MSLUG.DAT на
карте не трогается: приложение читает его разделы по заголовку. Каждый
записанный файл читается обратно и сверяется по SHA256; затем обновляется
BUILD.json на карте.
"""
import argparse
import hashlib
import io
import json
import re
import time
from ftplib import FTP, error_perm
from pathlib import Path

from install_ftp import credentials

ROOT = Path(__file__).resolve().parents[1]
FILES = {'_MSLUG.SPG': ROOT / 'build/launcher/_MSLUG.SPG', 'MSLUG.ELF': ROOT / 'build/esp/mslug.app.elf'}
FILES.update({p.name: p for p in sorted((ROOT / 'build/esp').glob('MSCODE*.ELF'))})


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--host', default='192.168.1.110')
    ap.add_argument('--remote', default='/GAMES/VDAC4/Metal Slug')
    a = ap.parse_args()
    build = re.search(r'MS_APP_BUILD (0x[0-9a-f]+)', (ROOT / 'build/target_runtime/build_id.h').read_text())[1]
    ftp = FTP(timeout=60)
    ftp.connect(a.host, 21)
    ftp.login(*credentials())
    ftp.cwd(a.remote)

    def get(name):
        data = bytearray()
        try:
            ftp.retrbinary('RETR ' + name, data.extend, blocksize=32768)
        except error_perm as e:
            if str(e).startswith('550'):
                return None
            raise
        return bytes(data)
    try:
        old = get('BUILD.json')
        manifest = json.loads(old) if old else {'files': {}}
        for name, path in FILES.items():
            raw = path.read_bytes()
            digest = hashlib.sha256(raw).hexdigest()
            remote = get(name)
            if remote is not None and hashlib.sha256(remote).hexdigest() == digest:
                print(f'{name}: без изменений', flush=True)
            else:
                t = time.monotonic()
                ftp.storbinary('STOR ' + name, io.BytesIO(raw), blocksize=8192)
                back = get(name)
                if back is None or hashlib.sha256(back).hexdigest() != digest:
                    raise RuntimeError(f'{name}: прочитанное обратно не совпало')
                print(f'{name}: {len(raw)} байт записано и сверено ({time.monotonic() - t:.1f} с)', flush=True)
            manifest['files'][name] = {'bytes': len(raw), 'sha256': digest}
        manifest['build_id'] = build
        manifest['code'] = 'C++ (tools/lift_cpp.py), no 68000 emulation'
        ftp.storbinary('STOR BUILD.json', io.BytesIO((json.dumps(manifest, indent=2) + '\n').encode()))
        print(f'BUILD.json: сборка {build}', flush=True)
    finally:
        try:
            ftp.quit()
        except Exception:
            ftp.close()


if __name__ == '__main__':
    main()
