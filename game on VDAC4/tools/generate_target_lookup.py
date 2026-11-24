"""Generate a small ROM-page dispatcher; no 4 MiB dense PC table on ESP."""
from pathlib import Path
import re
from prepare_roms import ROOT


def main():
    source = ROOT / 'build/native/generated'
    names = set()
    for path in source.glob('recomp_[0-9][0-9].c'):
        names.update(re.findall(r'void (r_([0-9A-Fa-f]{6}))\(void\)', path.read_text()))
    entries = sorted((int(address, 16), name) for name, address in names)
    if not entries or any(address & 4095 for address, _ in entries):
        raise RuntimeError('Expected page-aligned translated routines')
    lines = ['// Generated ROM-page dispatch. No instruction decoder on the target.',
             '#include <neogeorecomp/neogeo.h>']
    lines += [f'void {name}(void);' for _, name in entries]
    lines += ['ng_func_t ms_native_lookup(uint32_t pc) {',
              'if (pc >= 0xC00000u && pc < 0xD00000u) pc = 0xC00000u | (pc & 0x1FFFFu);',
              'switch ((pc & 0xFFFFFFu) >> 12) {']
    lines += [f'case 0x{address >> 12:x}: return {name};' for address, name in entries]
    lines += ['default: return 0;', '}}', 'const ng_func_entry_t ng_recomp_table[] = {']
    lines += [f'{{0x{address:06x}, {name}}},' for address, name in entries]
    lines += ['};', f'const size_t ng_recomp_count = {len(entries)};']
    (source / 'target_lookup.c').write_text('\n'.join(lines) + '\n', encoding='ascii')
    print(f'Target dispatcher: {len(entries)} ROM pages, zero dense allocation')


if __name__ == '__main__': main()
