"""Execute the assembled Z80 module loop, live progress and protected page map."""
import json
from pathlib import Path
import re
import sys
from prepare_roms import ROOT
try:
    from z80 import Z80Machine
except ImportError:
    sys.path.insert(0,'E:/zx/R-Type VDAC4/Build/PythonDeps')
    from z80 import Z80Machine


def main():
    out=ROOT/'build/launcher'
    symbols={n:int(v,16) for n,v in re.findall(r'^(\w+): EQU 0x([0-9a-fA-F]+)',(out/'mslug.sym').read_text(),re.M)}
    code=(out/'mslug_z80.bin').read_bytes()
    def cpu(entry,breaks=()):
        c=Z80Machine();c.set_memory_block(0x8000,code);c.pc=symbols[entry];c.sp=0x7100;c.set_memory_block(0x7100,b'\x00\x70');c.set_breakpoint(0x7000)
        for name in breaks:c.set_breakpoint(symbols[name])
        c.ticks_to_stop=50000;return c
    protected=[]
    for page in range(128,256):
        c=cpu('FastProtectPage');c.a=page;c.run();assert c.pc==0x7000
        assert c.a==(0x30 if page==0xf7 else page);protected.append(c.a)
    initial=cpu('Uploaded',('AllUploaded',));initial.run();assert initial.pc==symbols['AllUploaded']
    assert bytes(initial.memory[symbols['ElfSpec']+1:symbols['ElfSpec']+11])==b'MSLUG.ELF\0'
    order_h=(ROOT/'include/module_order.h').read_text()
    order=list(map(int,re.search(r'^#define MS_MODULE_BOOT_ORDER ([0-9,]+)$',order_h,re.M)[1].split(',')))
    cache_names=re.findall(r'"(M[0-9][A-Z2-7]{6}\.ELF)"',re.search(r'^#define MS_MODULE_CACHE_NAMES (.+)$',order_h,re.M)[1])
    for module in range(len(order)):
        c=cpu('Uploaded',('NextElf','ModulesUploaded','Proto_Send','WaitLong','SplashDraw'))
        c.set_memory_block(symbols['CodeModule'],bytes([module]));c.set_memory_block(symbols['AppStarted'],b'\x01')
        for at in (symbols['ElfSpec']+1,symbols['Query']+9):c.set_memory_block(at,f'MSCODE{order[module]}.ELF\0'.encode())
        replies=iter((0,0,1));requests=0
        for _ in range(20):
            c.ticks_to_stop=50000;c.run()
            if c.pc==symbols['Proto_Send']:
                assert c.a==0x78 and c.bc==1 and c.hl==symbols['CodeModule'];requests+=1
            elif c.pc==symbols['SplashDraw']:
                pass # Isolate the command handshake from the physical SPI registers.
            elif c.pc==symbols['WaitLong']:
                assert c.a==0xf8;c.set_memory_block(symbols['ProtoBuf'],bytes([next(replies)]))
            else:break
            c.af &= 0xfffe
            c.pc=int.from_bytes(c.memory[c.sp:c.sp+2],'little');c.sp+=2
        assert requests==3
        assert c.pc==symbols['ModulesUploaded' if module==len(order)-1 else 'NextElf']
        # ElfSpec — файл на карте (MSCODEn.ELF), Query+9 — имя модуля в кэше ESP (CodeCacheName).
        # После последнего модуля имена не меняются: в Query+9 остаётся то, что положено выше.
        last=module==len(order)-1
        following=order[min(module+1,len(order)-1)]
        query=f'MSCODE{following}.ELF' if last else cache_names[following]
        for at,expected in ((symbols['ElfSpec']+1,f'MSCODE{following}.ELF'),(symbols['Query']+9,query)):
            name=bytes(c.memory[at:at+12]).split(b'\0')[0].decode();assert name==expected,(module,name,expected)
    splash=json.loads((out/'splash.json').read_text())
    original_dl=(out/'splash.dl').read_bytes()
    for caption in ('LOADING MSLUG.ELF','LOADING MSCODE3.ELF','LINKING MSCODE3.ELF','LOADING MSLUG.DAT'):
        c=cpu('SplashPatchCaption');c.set_memory_block(0xc000,original_dl)
        c.set_memory_block(0x6000,caption.encode()+b'\0');c.set_memory_block(symbols['SplashCaption'],b'\x00\x60')
        c.ticks_to_stop=250000;c.run();assert c.pc==0x7000
        for p in range(splash['text_passes']):
            for i,ch in enumerate(caption.ljust(splash['text_slots'])):
                at=0xc000+4*(splash['text_word']+p*splash['text_stride']+i*2)
                word=int.from_bytes(c.memory[at:at+4],'little')
                assert word==0x010c0800+ord(ch)*8,(caption,p,i,hex(word))
    progress=[]
    previous=0
    for module in (4,0,1,2,3):
        for transferred in (0,8192,131072,500000,1000000):
            c=cpu('FtUpload',('SplashDraw',));c.set_memory_block(symbols['CodeModule'],bytes([module]));c.set_memory_block(symbols['FtOk'],b'\x01')
            c.set_memory_block(symbols['SplashFill'],previous.to_bytes(2,'little'))
            c.set_memory_block(symbols['ElfSize'],(1000000).to_bytes(4,'little'));c.set_memory_block(symbols['Offset'],transferred.to_bytes(4,'little'));c.run()
            value=int.from_bytes(c.memory[symbols['SplashFill']:symbols['SplashFill']+2],'little')
            # Доли по времени этапов на плате: строка таблицы FtModuleTable.
            rank=0 if module==4 else module+1;base,query,span=[(3,1,7),(11,19,49),(81,19,49),(151,19,49),(221,19,49)][rank]
            ratio=min(255,(transferred>>8)*256//(1000000>>8))
            assert value==max(previous,base+query+ratio*span//256),(module,transferred,previous,value)
            assert previous<=value<=291,(module,transferred,previous,value)
            previous=value;progress.append(value)
    marks=[]
    for module in (4,0,1,2,3):
        for routine in ('FtModuleBase','FtModuleQuery','FtModuleEnd'):
            c=cpu(routine,('SplashDraw',));c.set_memory_block(symbols['CodeModule'],bytes([module]));c.set_memory_block(symbols['FtOk'],b'\x01')
            c.set_memory_block(symbols['SplashFill'],b'\0\0');c.run()
            marks.append(int.from_bytes(c.memory[symbols['SplashFill']:symbols['SplashFill']+2],'little'))
    assert marks==[3,4,11, 11,30,79, 81,100,149, 151,170,219, 221,240,289],marks
    assert symbols['FT_AT_LINKED']==291 # = MS_LOAD_LINKED в target/esp/main/port.h
    blocks=[int(n) for n in re.findall(r'Block = #c000, (\d+),',(out/'mslug.ini').read_text())]
    assert len(blocks)==54 and len(set(blocks))==54 and 0xf7 not in blocks
    assert symbols['CodeEnd']<0xb800 and symbols['GraphicsCodeEnd']<0xbf00
    # Physical mouse ports must never be polled by this game's input path.
    for path in (ROOT/'launcher').glob('*.asm'):
        assert not re.search(r'#(?:FA|FB|FF)DF',path.read_text(encoding='utf-8'),re.I),path
    report={'passed':True,'module_files':['MSLUG.ELF',*(f'MSCODE{i}.ELF' for i in range(len(order)))],
            'waits_for_relocation_before_next_upload':True,
            'file_captions_in_all_hardware_passes':True,
            'progress':progress,'module_marks':marks,'protected_pages':len(protected),'spg_pages':blocks,
            'code_end':hex(symbols['CodeEnd']),'graphics_end':hex(symbols['GraphicsCodeEnd']),'scope':'assembled Z80 routines; mocked return before FT SPI'}
    (out/'check.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report))


if __name__=='__main__':main()
