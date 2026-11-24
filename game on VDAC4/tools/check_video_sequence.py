"""Validate a continuous game sequence with resource lifetime assertions enabled."""
import hashlib
import json
import re
from prepare_roms import ROOT

SOURCES=('src/ft_hq_video.cpp','src/ft_pair_video.cpp','src/ft_video.cpp','src/ft_texture_cache.cpp','src/hq_assets.cpp',
         'include/ft_hq_video.h','include/ft_video.h','include/ft_texture_cache.h','include/hq_assets.h','include/hq_geometry.h','include/graphics_layout.h')

def implementation():return hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in SOURCES)).hexdigest()

def main():
    text=(ROOT/'build/components-release-sequence.log').read_text()
    rows=[tuple(map(int,row)) for row in re.findall(r'\[sequence\] frame=(\d+) reads=(\d+) SDbytes=(\d+) upload=(\d+) copy=(\d+) decodes=(\d+) words=(\d+)',text)]
    passed=[r[0] for r in rows]==list(range(900,19000)) and 'interpreted instructions 0, 0 uncovered entry points' in text
    report={'passed':passed,'frames':len(rows),'first':900,'last':18999,'implementation_sha256':implementation(),
            'dat_sha256':hashlib.sha256((ROOT/'build/assets/MSLUG.DAT').read_bytes()).hexdigest(),
            'sd_requests':sum(r[1] for r in rows),'sd_bytes':sum(r[2] for r in rows),'upload_bytes':sum(r[3] for r in rows),
            'slot1_copy_bytes':sum(r[4] for r in rows),'frames_without_sd':sum(r[1]==0 for r in rows),'frames_without_upload':sum(r[3]==0 for r in rows),
            'max_dl_words':max((r[6] for r in rows),default=0),
            'scope':'every consecutive frame, actual component renderer, cached object words checked against original DL, writes forbidden to pending/front/previous resources; traffic counts, not measured Evo FPS'}
    (ROOT/'build/graphics/sequence-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    if not passed:raise SystemExit(1)

if __name__=='__main__':main()
