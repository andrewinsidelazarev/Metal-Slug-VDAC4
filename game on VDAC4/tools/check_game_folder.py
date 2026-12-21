"""Run the assembled LocateInstalledGame (launcher/installed_path.asm) against mocked FAT32 calls.

The game folder is the folder Wild Commander started the SPG from (active panel path in page #F7),
else /GAMES/VDAC4/Metal Slug. The Z80 memory is flat here, so «page #F7 at #C000» is the WC path
data written at #C000+#1000/#2000/#1FFC. Each case builds a directory tree, runs the routine and
checks the result: carry, GameDir, BootMessage and the error code.
"""
import json
import re
import sys
from prepare_roms import ROOT
try:
    from z80 import Z80Machine
except ImportError:
    sys.path.insert(0, 'E:/zx/R-Type VDAC4/Build/PythonDeps')
    from z80 import Z80Machine

OUT = ROOT / 'build/launcher'
SYMBOLS = {n: int(v, 16) for n, v in re.findall(r'^(\w+): EQU 0x([0-9a-fA-F]+)', (OUT / 'mslug.sym').read_text(), re.M)}
CODE = (OUT / 'mslug_z80.bin').read_bytes()
_INC = (ROOT / 'launcher/fat32/fat32.inc').read_text()
_BASE = int(re.search(r'^FAT32_BASE\s+EQU #([0-9A-Fa-f]+)', _INC, re.M)[1], 16)
FAT_CALLS = {n: _BASE + 3 * int(i) for n, i in re.findall(r'^(FAT32_\w+)\s+EQU FAT32_BASE\+(\d+)\*3', _INC, re.M)
             if n in ('FAT32_SET_ROOT', 'FAT32_FIND', 'FAT32_SET_DIR', 'FAT32_GET_DIR_CLUSTER')}
assert len(FAT_CALLS) == 4, FAT_CALLS
RETURN = 0x7000


class Tree:
    """Directories by cluster: {cluster: {name.upper(): (is_dir, cluster)}}; root is cluster 2."""

    def __init__(self, paths):
        self.dirs = {2: {}}
        self.next = 3
        for path in paths:
            cur = 2
            parts = [p for p in path.strip('/').split('/') if p]
            for i, part in enumerate(parts):
                is_dir = i < len(parts) - 1 or not part.upper().endswith(('.ELF', '.DAT', '.SPG'))
                entry = self.dirs[cur].get(part.upper())
                if entry is None:
                    entry = (is_dir, self.next if is_dir else 0)
                    if is_dir:
                        self.dirs[self.next] = {}
                        self.next += 1
                    self.dirs[cur][part.upper()] = entry
                cur = entry[1]


def run(tree, wc=None, panel='A'):
    c = Z80Machine()
    c.set_memory_block(0x8000, CODE)
    c.sp = 0x7100
    c.set_memory_block(0x7100, RETURN.to_bytes(2, 'little'))
    c.pc = SYMBOLS['LocateInstalledGame']
    for at in (RETURN, SYMBOLS['ScanGeometry'], *FAT_CALLS.values()):
        c.set_breakpoint(at)
    c.set_memory_block(0xC000, bytes(0x3000))
    if wc is not None:
        c.memory[0xC000 + 0x1FFC] = ord(panel)
        at = 0xC000 + (0x1000 if panel == 'A' else 0x2000)
        c.set_memory_block(at, wc)
    state = {'cur': 2, 'found': None, 'finds': []}
    for _ in range(200):
        c.ticks_to_stop = 200000
        c.run()
        pc = c.pc
        if pc == RETURN:
            break
        if pc == SYMBOLS['ScanGeometry']:
            c.af = (c.af & 0xFF00) | 0x40            # Z: geometry read
        elif pc == FAT_CALLS['FAT32_SET_ROOT']:
            state['cur'] = 2
            c.af = c.af & 0xFFFE                    # NC
        elif pc == FAT_CALLS['FAT32_FIND']:
            spec = bytes(c.memory[c.hl:c.hl + 300])
            kind, name = spec[0], spec[1:spec.index(0, 1)].decode('latin-1')
            state['finds'].append(('dir ' if kind == 0x10 else 'file ') + name)
            entry = tree.dirs[state['cur']].get(name.upper())
            ok = entry is not None and entry[0] == (kind == 0x10)
            state['found'] = entry if ok else None
            c.af = (c.af & 0xFF00) | (0x00 if ok else 0x40)   # NC; NZ found / Z missing
        elif pc == FAT_CALLS['FAT32_SET_DIR']:
            state['cur'] = state['found'][1]
            c.af = (c.af & 0xFF00) | 0x40          # Z: entered
        elif pc == FAT_CALLS['FAT32_GET_DIR_CLUSTER']:
            c.set_memory_block(c.de, state['cur'].to_bytes(4, 'little'))
            c.af = c.af & 0xFF00
        else:
            raise AssertionError(f'stopped at {pc:04X}')
        c.pc = int.from_bytes(c.memory[c.sp:c.sp + 2], 'little')
        c.sp += 2
    else:
        raise AssertionError('no return')
    carry = c.af & 1
    message = int.from_bytes(c.memory[SYMBOLS['BootMessage']:SYMBOLS['BootMessage'] + 2], 'little')
    text = bytes(c.memory[message:message + 60]).split(b'\0')[0].decode('latin-1') if carry else ''
    game = int.from_bytes(c.memory[SYMBOLS['GameDir']:SYMBOLS['GameDir'] + 4], 'little')
    return carry, game, text, (c.af >> 8) & 0xFF, state['finds']


def wc_path(text):
    return text.encode('latin-1') + b'\xff'


def path_cluster(tree, path):
    cur = 2
    for part in [p for p in path.strip('/').split('/') if p]:
        cur = tree.dirs[cur][part.upper()][1]
    return cur


def main():
    game = ['MSLUG.ELF', 'MSLUG.DAT', '_MSLUG.SPG']
    results = {}

    def case(name, tree, expect_dir, **kw):
        carry, cluster, text, a, finds = run(tree, **kw)
        if expect_dir is None:
            assert carry, (name, 'expected failure', finds)
        else:
            assert not carry, (name, text, finds)
            assert cluster == path_cluster(tree, expect_dir), (name, cluster, finds)
        results[name] = {'carry': carry, 'message': text, 'code': hex(a) if carry else None, 'finds': finds}

    standard = '/GAMES/VDAC4/Metal Slug'
    moved = '/Metal-Slug-VDAC4-1.1/GAMES/VDAC4/Metal Slug'
    both = Tree([f'{standard}/{f}' for f in game] + [f'{moved}/{f}' for f in game])
    only_moved = Tree([f'{moved}/{f}' for f in game])
    only_standard = Tree([f'{standard}/{f}' for f in game] + ['/OTHER/X.TXT'])
    root = Tree(game)
    case('standard folder, no WC path', only_standard, standard)
    case('standard folder, WC path elsewhere', only_standard, standard, wc=wc_path('0:\\OTHER\\'))
    case('moved folder, left panel', only_moved, moved, wc=wc_path('0:\\Metal-Slug-VDAC4-1.1\\GAMES\\VDAC4\\Metal Slug\\'))
    case('moved folder, right panel', only_moved, moved, wc=wc_path('0:\\Metal-Slug-VDAC4-1.1\\GAMES\\VDAC4\\Metal Slug\\'), panel='B')
    case('moved folder, no closing backslash', only_moved, moved, wc=wc_path('0:\\Metal-Slug-VDAC4-1.1\\GAMES\\VDAC4\\Metal Slug'))
    case('both copies, started from the moved one', both, moved, wc=wc_path('0:\\Metal-Slug-VDAC4-1.1\\GAMES\\VDAC4\\Metal Slug\\'))
    case('game in the card root', root, '/', wc=wc_path('0:\\'))
    case('moved folder, no WC path', only_moved, None)
    case('moved folder, WC panel marker invalid', only_moved, None, wc=wc_path('0:\\Metal-Slug-VDAC4-1.1\\GAMES\\VDAC4\\Metal Slug\\'), panel='C')
    case('moved folder, WC path not terminated', only_moved, None, wc=b'0:\\' + b'A\\' * 200)
    case('WC folder without the DAT', Tree([f'{moved}/MSLUG.ELF']), None, wc=wc_path('0:\\Metal-Slug-VDAC4-1.1\\GAMES\\VDAC4\\Metal Slug\\'))
    missing = results['moved folder, no WC path']
    assert missing['message'] == 'NO MSLUG.ELF AND MSLUG.DAT    NEXT TO THE SPG' and missing['code'] == '0xf1', missing
    print(json.dumps({'passed': True, 'cases': results}, ensure_ascii=False, indent=1))


if __name__ == '__main__':
    main()
