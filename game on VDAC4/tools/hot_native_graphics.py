"""Pin the current native renderer's frequently read DAT lines in Evo RAM."""
import argparse,json,hashlib
from collections import Counter
from pathlib import Path
import numpy as np
from prepare_roms import ROOT

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('traces',nargs='+',type=Path)
    p.add_argument('--budget',type=int,default=2560*1024)
    a=p.parse_args()
    sections=json.loads((ROOT/'build/assets/MSLUG.json').read_text())['sections']
    prom=sections['PROM'];old=json.loads((ROOT/'build/assets/hot-sectors.json').read_text())
    # Keep previously measured program pages. Generated C++ still reads ROM
    # data tables; they are not part of the graphics trace.
    chosen={s for s in old['sectors'] if prom['offset']<=s*512<prom['offset']+prom['bytes']}
    program=len(chosen);weights=Counter();sources=[]
    gpu=sections['NGPU'];begin=gpu['offset'];end=begin+gpu['bytes']
    for path in a.traces:
        raw=path.read_bytes();rows=np.frombuffer(raw,dtype='<u4').reshape(-1,3)
        for frame,offset,size in rows.tolist():
            if begin<=offset<end:
                for line in range(offset//4096,(offset+size+4095)//4096):weights[line]+=1
        sources.append({'path':path.relative_to(ROOT).as_posix() if path.is_absolute() else path.as_posix(),'sha256':hashlib.sha256(raw).hexdigest(),'reads':len(rows)})
    ranked=sorted(weights,key=lambda line:(-weights[line],line))
    for line in ranked:
        sectors=set(range(line*8,line*8+8));extra=sectors-chosen
        if (len(chosen)+len(extra))*512<=a.budget:chosen.update(extra)
    total=sum(weights.values());covered=sum(n for line,n in weights.items() if all(s in chosen for s in range(line*8,line*8+8)))
    report={'sectors':sorted(chosen),'bytes':len(chosen)*512,'program_sectors':program,'graphics_sectors':len(chosen)-program,
            'graphics_distinct_lines':len(weights),'graphics_line_read_coverage':covered/total if total else 1,
            'budget':a.budget,'selection_unit':4096,'sources':sources}
    (ROOT/'build/assets/hot-sectors.json').write_text(json.dumps(report)+'\n',encoding='utf-8')
    print(json.dumps({k:v for k,v in report.items() if k!='sectors'},indent=2))
if __name__=='__main__':main()
