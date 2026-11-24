"""Install and read back the complete native package in its own SD directory."""
import argparse,hashlib,io,json,time
from ftplib import FTP,error_perm
from prepare_roms import ROOT
from install_ftp import credentials

def digest(path):
    h=hashlib.sha256()
    with path.open('rb') as f:
        for b in iter(lambda:f.read(1024*1024),b''):h.update(b)
    return h.hexdigest()

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--host',default='192.168.1.110')
    p.add_argument('--remote',default='/GAMES/VDAC4/Metal Slug+');a=p.parse_args()
    local=ROOT/'dist/GAMES/VDAC4/Metal Slug';manifest=json.loads((local/'BUILD.json').read_text(encoding='utf-8'))
    for name,row in manifest['files'].items():
        path=local/name
        if path.stat().st_size!=row['bytes'] or digest(path)!=row['sha256']:raise ValueError('Invalid local package: '+name)
    ftp=FTP(timeout=60);ftp.connect(a.host,21);ftp.login(*credentials());installed=[];verified=[]
    try:
        parent,leaf=a.remote.rsplit('/',1);ftp.cwd(parent)
        try:ftp.mkd(leaf)
        except error_perm as e:
            if not str(e).startswith('550'):raise
        ftp.cwd(a.remote)
        if ftp.pwd().rstrip('/').casefold()!=a.remote.rstrip('/').casefold():raise ValueError('Wrong SD directory')
        ftp.voidcmd('TYPE I')
        def remote_hash(name):
            h=hashlib.sha256();ftp.retrbinary('RETR '+name,h.update,blocksize=32768);return h.hexdigest()
        # The launch entry is written after all of its dependencies are verified.
        order=['MSLUG.DAT',*(f'MSCODE{i}.ELF' for i in range(4)),'MSLUG.ELF','_MSLUG.SPG']
        for name in order:
            row=manifest['files'][name];same=False
            try:same=ftp.size(name)==row['bytes'] and remote_hash(name)==row['sha256']
            except error_perm as e:
                if not str(e).startswith('550'):raise
            if not same:
                began=time.monotonic();sent=0;last=began
                def progress(block):
                    nonlocal sent,last
                    sent+=len(block);now=time.monotonic()
                    if now-last>=30:
                        print(f'{name}: {sent}/{row["bytes"]} bytes, {sent/(now-began)/1024:.0f} KiB/s',flush=True);last=now
                with (local/name).open('rb') as f:ftp.storbinary('STOR '+name,f,blocksize=8192,callback=progress)
                if remote_hash(name)!=row['sha256']:raise ValueError('SD read-back mismatch: '+name)
                installed.append(name)
            verified.append(name);print(name+': SHA256 verified',flush=True)
        for name in ('README.txt','BUILD.json'):
            raw=(local/name).read_bytes();ftp.storbinary('STOR '+name,io.BytesIO(raw),blocksize=8192)
            if remote_hash(name)!=hashlib.sha256(raw).hexdigest():raise ValueError('Manifest read-back mismatch: '+name)
        result={'build_id':manifest['build_id'],'host':a.host,'remote':a.remote,'written':installed,'verified':verified,'hardware_launched':False}
        (ROOT/'build/optimization-20261116/install-report.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8');print(json.dumps(result,indent=2),flush=True)
    finally:
        try:ftp.quit()
        except OSError:ftp.close()
if __name__=='__main__':main()
