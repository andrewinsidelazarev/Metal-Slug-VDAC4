"""Compare the target's state-only video against the original palette code."""
import hashlib
import json
from pathlib import Path
import re
import subprocess

root=Path(__file__).resolve().parents[1]
build=root/'build/object-state-reference'
build.mkdir(parents=True,exist_ok=True)
original=root/'third_party/metalslug/neogeorecomp/src/video.c'
source=original.read_text()
def function(name):
    match=re.search(r'^(?:static )?(?:uint32_t|uint16_t|void) '+name+r'\([^)]*\)\s*\{',source,re.M)
    assert match,name
    begin=match.start();at=source.index('{',match.start());depth=1;at+=1
    while depth:
        depth+=(source[at]=='{')-(source[at]=='}');at+=1
    return source[begin:at]

names=('color_to_argb','pal_read','pal_write','pal_select_bank')
text='#include <stdint.h>\nstatic uint16_t s_palram[2][4096];\nstatic uint32_t s_pens[2][4096];\nstatic int s_pal_bank;\n'
text+='\n'.join(function(name) for name in names)
for name in names:text=re.sub(r'\b'+name+r'\b','reference_'+name,text)
text+='\nconst uint32_t* reference_colors(void){return s_pens[s_pal_bank];}\n'
reference=build/'reference_palette.c';reference.write_text(text)
cmake='E:/zx/esp/.espressif/tools/cmake/4.0.3/bin/cmake.exe'
subprocess.run([cmake,'-S',str(root/'tests/object_state'),'-B',str(build),'-G','Visual Studio 17 2022','-A','x64',f'-DREFERENCE_SOURCE={reference.as_posix()}'],check=True,capture_output=True)
subprocess.run([cmake,'--build',str(build),'--config','Release','--parallel','4'],check=True,capture_output=True)
result=subprocess.run([str(build/'Release/object_state_test.exe')],check=True,capture_output=True,text=True)
report={'passed':True,'palette_values_per_bank':65536,'banks':2,
        'reference_sha256':hashlib.sha256(original.read_bytes()).hexdigest(),
        'target_sha256':hashlib.sha256((root/'target/esp/main/object_state.c').read_bytes()).hexdigest(),
        'result':result.stdout.strip()}
(build/'report.json').write_text(json.dumps(report,indent=2)+'\n')
print(result.stdout,end='')
