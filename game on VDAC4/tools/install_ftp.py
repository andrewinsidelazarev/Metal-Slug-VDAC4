"""Deploy changed Metal Slug executables over FTP, keeping the verified DAT."""
import argparse
import ast
from datetime import datetime,timezone
from ftplib import FTP,error_perm
import hashlib
import io
import json
import os
from pathlib import Path
import time
from prepare_roms import ROOT


def credentials():
    # Reuse the user's existing VDAC4 deploy configuration, without copying or
    # printing its password. Only constants/environment lookups are accepted.
    config=ROOT.parent/'R-Type VDAC4/Source/Tools/install_vdac4_ftp.py'
    tree=ast.parse(config.read_text(encoding='utf-8'))
    login=next(n for n in ast.walk(tree) if isinstance(n,ast.Call) and isinstance(n.func,ast.Attribute)
               and n.func.attr=='login' and isinstance(n.func.value,ast.Name) and n.func.value.id=='ftp')
    def value(node):
        if isinstance(node,ast.Constant) and isinstance(node.value,str):return node.value
        if isinstance(node,ast.Call) and isinstance(node.func,ast.Attribute) and node.func.attr=='get' and ast.unparse(node.func.value)=='os.environ':
            args=[value(arg) for arg in node.args];return os.environ.get(*args)
        raise RuntimeError('Existing FTP credentials need review; no credentials were printed')
    return [value(arg) for arg in login.args]


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host',default='192.168.1.110')
    parser.add_argument('--remote',default='/GAMES/VDAC4/Metal Slug')
    parser.add_argument('--check-only',action='store_true');args=parser.parse_args()
    local=ROOT/'dist/GAMES/VDAC4/Metal Slug';manifest=json.loads((local/'BUILD.json').read_text())
    if manifest.get('release_status')=='rejected_by_user':
        raise RuntimeError('This candidate was rejected by the user; FTP delivery cancelled: '+manifest['build_id'])
    for name,row in manifest['files'].items():
        raw=(local/name).read_bytes()
        if len(raw)!=row['bytes'] or hashlib.sha256(raw).hexdigest()!=row['sha256']:raise RuntimeError(f'Local package mismatch: {name}')
    ftp=FTP(timeout=45);writes=[];verified=[];removed=[]
    def retrieve(name,missing_ok=False):
        data=bytearray()
        try:ftp.retrbinary('RETR '+name,data.extend,blocksize=32768)
        except error_perm as error:
            if missing_ok and str(error).startswith('550'):return None
            raise
        return bytes(data)
    try:
        ftp.connect(args.host,21);ftp.login(*credentials());ftp.cwd(args.remote)
        if ftp.pwd().rstrip('/').casefold()!=args.remote.rstrip('/').casefold():raise RuntimeError('Unexpected FTP directory')
        previous=json.loads(retrieve('BUILD.json'));ftp.voidcmd('TYPE I')
        changed_code=[]
        # Retain the previously verified DAT; code ELFs may shrink in this update.
        for name,row in manifest['files'].items():
            if name in ('MSLUG.ELF','_MSLUG.SPG'):continue
            old=previous.get('files',{}).get(name,{})
            if old.get('sha256')!=row['sha256'] or ftp.size(name)!=row['bytes']:
                if name.startswith('MSCODE') and name.endswith('.ELF'):
                    changed_code.append(name);continue
                raise RuntimeError(f'{name} differs; stopped before writing the update')
            verified.append({'file':name,'sha256':row['sha256'],'bytes':row['bytes'],'readback_this_transfer':False,
                             'verification':'prior verified card copy + remote BUILD.json + FTP SIZE'})
        print(f'FTP {args.host}: connected; remote build {previous["build_id"]}; unchanged files verified by manifest and size',flush=True)
        if changed_code:print('Changed code modules: '+', '.join(sorted(changed_code)),flush=True)
        if args.check_only:return
        for name in (*sorted(changed_code),'MSLUG.ELF','README.txt','_MSLUG.SPG','BUILD.json'):
            raw=(local/name).read_bytes();expected=hashlib.sha256(raw).hexdigest()
            remote=retrieve(name,missing_ok=True)
            if remote is None or hashlib.sha256(remote).hexdigest()!=expected:
                began=time.monotonic();sent=0;last=began
                def progress(block):
                    nonlocal sent,last
                    sent+=len(block);now=time.monotonic()
                    if now-last>=10:print(f'{name}: {sent}/{len(raw)} bytes',flush=True);last=now
                ftp.storbinary('STOR '+name,io.BytesIO(raw),blocksize=8192,callback=progress)
                writes.append({'file':name,'bytes':len(raw),'seconds':time.monotonic()-began})
                remote=retrieve(name)
            if hashlib.sha256(remote).hexdigest()!=expected:raise RuntimeError(f'FTP readback SHA256 mismatch: {name}')
            verified.append({'file':name,'sha256':expected,'bytes':len(raw),'readback_this_transfer':True})
            print(f'{name}: readback SHA256 verified',flush=True)
        # User-requested rename. Remove the old launch entry only after the new
        # underscore-prefixed SPG and its manifest have both been read back.
        try:ftp.size('MSLUG.SPG')
        except error_perm as error:
            if not str(error).startswith('550'):raise
        else:
            ftp.delete('MSLUG.SPG');removed.append('MSLUG.SPG')
            try:ftp.size('MSLUG.SPG')
            except error_perm as error:
                if not str(error).startswith('550'):raise
            else:raise RuntimeError('Old MSLUG.SPG still exists after rename cleanup')
            print('Old MSLUG.SPG removed; launch _MSLUG.SPG',flush=True)
    finally:
        try:ftp.quit()
        except Exception:ftp.close()
    report={'status':'delivered_and_readback_verified','build':manifest['build_id'],'transport':'FTP',
            'destination':f'ftp://{args.host}{args.remote}','verified_at':datetime.now(timezone.utc).isoformat(),
            'writes':writes,'files':verified,'removed':removed,'full_dat_transfer':False}
    (ROOT/'build/delivery_status.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({'status':report['status'],'build':report['build'],'bytes_written':sum(row['bytes'] for row in writes)},indent=2))


if __name__=='__main__':main()
