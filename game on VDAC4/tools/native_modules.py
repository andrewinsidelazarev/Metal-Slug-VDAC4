"""Bind translated code through a small explicit ABI, for sequential ELF loading."""
import re
from prepare_roms import ROOT
from target_runtime import replace_once


def write(path,text):
    if not path.exists() or path.read_text()!=text:path.write_text(text)


def main():
    out=ROOT/'build/modules';out.mkdir(parents=True,exist_ok=True)
    ng=ROOT/'third_party/metalslug/neogeorecomp/include/neogeorecomp'
    inc=out/'include/neogeorecomp';inc.mkdir(parents=True,exist_ok=True)
    cpu=(ng/'cpu.h').read_text()
    cpu=replace_once(cpu,'extern ng_cpu_t ng_cpu;', '''#include "native_module.h"
extern MsNativeApi ms_native_api_storage;
#define ms_native_api (&ms_native_api_storage)
#define ng_cpu (*(ng_cpu_t*)ms_native_api->cpu)''')
    for name,field in [('ng_cycles','cycles'),('ng_next_event','next_event'),('ng_icount','icount')]:
        cpu,n=re.subn(r'extern (?:int64_t|uint64_t)\s+'+name+r';[^\n]*',f'#define {name} (*ms_native_api->{field})',cpu)
        if n!=1:raise RuntimeError(name)
    for name,field in [('ng_set_sr','set_sr'),('ng_exception','exception')]:
        cpu,n=re.subn(r'void '+name+r'\([^;]+;',f'#define {name} (ms_native_api->{field})',cpu)
        if n!=1:raise RuntimeError(name)
    write(inc/'cpu.h',cpu)
    bus=(ng/'bus.h').read_text()
    bus=replace_once(bus,'#include <stddef.h>','#include <stddef.h>\n#include "cpu.h"')
    for name,field in [('ng_rmap','rmap'),('ng_wmap','wmap')]:
        bus=replace_once(bus,f'extern uint8_t *{name}[256];',f'#define {name} (ms_native_api->{field})')
    for name,field in [('ng_r8_slow','r8'),('ng_r16_slow','r16'),('ng_w8_slow','w8'),('ng_w16_slow','w16')]:
        bus,n=re.subn(r'(?:uint8_t|uint16_t|void)\s+'+name+r'\([^;]+;',f'#define {name} (ms_native_api->{field})',bus)
        if n!=1:raise RuntimeError(name)
    write(inc/'bus.h',bus)
    gen=ROOT/'build/native/generated'
    common=(gen/'recomp_common.h').read_text().replace('void ng_bad_dispatch(uint32_t pc);','#define ng_bad_dispatch (ms_native_api->bad_dispatch)')
    write(out/'recomp_common.h',common)
    all_entries=[]
    for group in range(4):
        entries=[]
        for part in range(group*4,group*4+4):
            name=f'recomp_{part:02}.c';text=(gen/name).read_text();write(out/name,text)
            entries+=re.findall(r'void (r_([0-9A-Fa-f]{6}))\(void\)',text)
        entries.sort(key=lambda e:int(e[1],16));all_entries+=entries
        lines=['#include "recomp_common.h"','MsNativeApi ms_native_api_storage;']
        lines+=[f'void {name}(void);' for name,_ in entries]
        lines+=['static const MsNativeEntry entries[]={']+[f'{{0x{pc},{name}}},' for name,pc in entries]+['};']
        lines+=[f'static const MsNativeModule module={{1,{len(entries)},entries}};',
                '#ifdef _WIN32','__declspec(dllexport)','#endif',
                'int main(int argc,char** argv) {',
                'if(argc<3||!argv[1]||!argv[2])return 0;',
                'ms_native_api_storage=*(const MsNativeApi*)argv[1];if(ms_native_api->version!=1)return 0;',
                '*(const MsNativeModule**)argv[2]=&module;return 1;}']
        write(out/f'entry{group}.c','\n'.join(lines)+'\n')
    print(f'4 native modules: {len(all_entries)} pages, explicit CPU/bus ABI')


if __name__=='__main__':main()
