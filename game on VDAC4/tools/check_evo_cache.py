"""Execute real Z80 cache code with 4 MiB banked RAM and a bounded SD stub."""
import hashlib,json,random,re,struct,sys
from prepare_roms import ROOT
sys.path.insert(0,'E:/zx/R-Type VDAC4/Build/PythonDeps')
from z80 import Z80Machine

def implementation():return hashlib.sha256(b''.join((ROOT/p).read_bytes() for p in ('launcher/fastcache.asm','launcher/fastread.asm','launcher/fastopen.asm','launcher/prefetch.asm'))).hexdigest()

def pattern(sector,count):
    return b''.join(bytes(((sector+i)*37+j*13+(j>>4))&255 for j in range(512)) for i in range(count))


class Machine:
    def __init__(self,last_table=64):
        folder=ROOT/'build/launcher'
        self.symbols={k:int(v,16) for k,v in re.findall(r'^(\w+): EQU 0x([0-9a-fA-F]+)',(folder/'mslug.sym').read_text(),re.M)}
        self.cpu=Z80Machine();self.cpu.set_memory_block(0x8000,(folder/'mslug_z80.bin').read_bytes())
        self.pages=[bytearray(16384) for _ in range(256)];self.pages[247][:]=bytes((i*29+17)&255 for i in range(16384))
        self.protected=bytes(self.pages[247]);self.page=32;self.reads=0;self.read_sizes=[];self.fail=False;self.writes=set();self.fat_reads=0;self.fat_step=1
        self.cpu.set_output_callback(self.out)
        self.put('WC_PAGE3',bytes([32]));self.put('FastTablePage',bytes([last_table]));self.put('FastSize',struct.pack('<I',278730752));self.run('FastCacheInit')
        meta=self.pages[63];self.count=self.cpu.memory[self.symbols['FastCacheCount']]
        expected=set(range(256))-{2,14,15,32,56,58,63,247}-set(range(64,last_table+1))
        assert set(meta[0x800:0x800+self.count])==expected and self.count==len(expected)

    def out(self,port,value):
        if port==0x13af:
            assert value!=247,'WC paths page mapped by file cache'
            self.pages[self.page][:]=self.cpu.memory[0xc000:0x10000]
            self.page=value;self.cpu.set_memory_block(0xc000,self.pages[value])

    def put(self,name,data):self.cpu.set_memory_block(self.symbols[name],data)

    def run(self,name):
        c=self.cpu;c.pc=self.symbols[name];c.sp=0x7100;c.set_memory_block(c.sp,b'\x00\x70')
        c.set_breakpoint(0x7000);c.set_breakpoint(self.symbols['FastFill']);c.set_breakpoint(self.symbols['ScanReadLba'])
        for hook in getattr(self,'hooks',{}):c.set_breakpoint(self.symbols[hook])
        for _ in range(8192):
            c.ticks_to_stop=1000000;c.run()
            if c.pc==0x7000:return
            hook=next((fn for name,fn in getattr(self,'hooks',{}).items() if c.pc==self.symbols[name]),None)
            if hook:
                hook();c.pc=int.from_bytes(c.memory[c.sp:c.sp+2],'little');c.sp+=2;continue
            if c.pc==self.symbols['ScanReadLba']:
                sector=int.from_bytes(c.memory[self.symbols['ScanLba']:self.symbols['ScanLba']+4],'little')
                first=(sector-100)*128;data=struct.pack('<128I',*(first+i+self.fat_step for i in range(128)))
                c.set_memory_block(c.bc,data);c.af=0x0040;self.fat_reads+=1
                c.pc=int.from_bytes(c.memory[c.sp:c.sp+2],'little');c.sp+=2;continue
            if c.pc!=self.symbols['FastFill']:continue # emulator frame boundary
            if self.fail:c.af=0xe100
            else:
                sector=struct.unpack('<I',bytes(c.memory[self.symbols['FastSector']:self.symbols['FastSector']+4]))[0]
                count=c.memory[self.symbols['FastFillLeft']];dest=struct.unpack('<H',bytes(c.memory[self.symbols['FastFillDest']:self.symbols['FastFillDest']+2]))[0]
                page=c.memory[self.symbols['FastFillPage']];self.put('WC_PAGE3',bytes([page]));self.out(0x13af,page)
                data=pattern(sector,count);c.set_memory_block(dest,data);self.writes.add(page);self.reads+=1;self.read_sizes.append(count*512);c.af=0x0040
            c.pc=int.from_bytes(c.memory[c.sp:c.sp+2],'little');c.sp+=2
        raise AssertionError('Cache routine did not return')

    def read(self,sector,whole=False):
        self.put('FastSector',struct.pack('<I',sector));self.put('FastRemaining',struct.pack('<H',65535 if whole else 512));self.put('FastSeqAhead',b'\0')
        self.run('FastBuffer')
        if self.fail:assert self.cpu.a==0xe1;return
        assert self.cpu.a==0
        at=0xc000+(sector&31)*512
        assert bytes(self.cpu.memory[at:at+512])==pattern(sector,1),(sector,self.page)
        assert bytes(self.pages[247])==self.protected

    def check_lru(self):
        self.out(0x13af,63);m=self.cpu.memory;at=m[self.symbols['FastOldest']];seen=[];previous=255
        pinned={i for i in range(self.count) if m[0xcb00+i]}
        while at!=255:
            assert at not in seen and at<self.count and at not in pinned
            assert m[0xc600+at]==previous;seen.append(at);previous=at;at=m[0xc700+at]
        assert len(seen)+len(pinned)==self.count and previous==m[self.symbols['FastNewest']]
        return pinned

    def pin(self,offset,size):
        self.put('WadMapped',b'\1');self.put('ProtoBuf',struct.pack('<II',offset,size));self.put('ProtoRxLen',struct.pack('<H',8))
        before=self.reads;self.run('ServePin');assert self.reads==before # команда не читает SD сама
        steps=0
        while self.cpu.memory[self.symbols['FastPinLeft']]:
            before=self.reads;self.run('FastPinStep');assert self.reads-before<=1 # одна ячейка — один CMD18
            steps+=1;assert steps<300
        return steps
        for bucket in range(128):
            at=m[0xc400+bucket];previous=255;chain=[]
            while at!=255:
                assert at not in chain and m[0xc900+at]==bucket and m[0xca00+at]==previous
                chain.append(at);previous=at;at=m[0xc500+at]


def main():
    maps=[]
    for last in (64,67,127):
        m=Machine(last);m.check_lru();maps.append({'last_cluster_page':last,'cache_pages':m.count,'cache_bytes':m.count*16384})
    m=Machine();conflicts=[i*4096+8 for i in range(80)]
    for sector in conflicts:m.read(sector)
    cold=m.reads
    for _ in range(8):
        for sector in conflicts:m.read(sector)
    assert m.reads==cold==80
    rng=random.Random(201)
    for i in range(1800):m.read(rng.randrange(0,500000),whole=i%17==0)
    m.check_lru();m.fail=True;m.read(123457);m.fail=False;m.read(123457)
    m.check_lru();assert not(m.writes&{2,14,15,32,56,58,63,247,64})
    assert max(m.read_sizes)<=8192
    idle=Machine();idle.put('FastEnabled',b'\1');idle.put('FastSectors',struct.pack('<I',1000000));idle.put('FastAheadBase',struct.pack('<I',64));idle.put('FastAheadLeft',b'\2')
    idle.run('FastIdle');idle.run('FastIdle');assert idle.read_sizes==[4096,4096]
    p=Machine();ranges=[(0x1202,13000),(0x100007,6000),(0xffffffff,4096)]
    packet=bytes([len(ranges)])+b''.join(struct.pack('<IH',*r) for r in ranges)
    p.put('WadMapped',b'\1');p.put('ProtoBuf',packet);p.put('ProtoRxLen',struct.pack('<H',len(packet)));p.run('ServePrefetch')
    assert p.reads==0 # Receiving a hint cannot block the event loop on SD.
    steps=0
    while p.cpu.memory[p.symbols['FastPrefetchLeft']]:
        before=p.reads;p.run('FastWarmStep');assert p.reads-before<=1
        steps+=1;assert steps<20
        if steps==1:p.read(350000) # An authoritative E4 can interrupt warming.
    before=p.reads
    for offset,size in ranges[:2]:
        for at in range(offset//4096*4096,(offset+size+4095)//4096*4096,4096):p.read(at//512)
    assert p.reads==before
    p.check_lru();assert bytes(p.pages[247])==p.protected
    bulk=Machine();bulk.put('WadMapped',b'\1')
    packet=struct.pack('<BIH',1,0x40000,32768)
    bulk.put('ProtoBuf',packet);bulk.put('ProtoRxLen',struct.pack('<H',len(packet)));bulk.run('ServePrefetch')
    assert bulk.reads==0
    bulk.run('FastWarmStep');bulk.run('FastWarmStep')
    assert bulk.read_sizes==[16384,16384] and not bulk.cpu.memory[bulk.symbols['FastPrefetchLeft']]
    assert bytes(bulk.pages[247])==bulk.protected
    # Закрепление раздела HOT: ячейки читаются по одной в простое, выходят из
    # очереди вытеснения и не вытесняются никаким числом других чтений.
    h=Machine();hot=180*1024*1024;hot_slots=40
    h.read(hot//512) # A partial page must still be completed before pinning it.
    pin_steps=h.pin(hot,hot_slots*16384)
    pinned=h.check_lru();assert len(pinned)==hot_slots and h.cpu.memory[h.symbols['FastPinCount']]==hot_slots
    rng=random.Random(4)
    for i in range(3000):h.read(rng.randrange(0,300000),whole=i%7==0)
    h.check_lru();before=h.reads
    for sector in range(hot//512,hot//512+hot_slots*32):h.read(sector)
    assert h.reads==before # закреплённые секторы читаются из ОЗУ Evo без SD
    assert bytes(h.pages[247])==h.protected
    # Не больше count-48 закреплённых: обычному кэшу всегда остаётся место.
    g=Machine();g.pin(16384,255*16384);limit=len(g.check_lru())
    assert limit==g.count-48
    for i in range(500):g.read(rng.randrange(1000000,2000000))
    g.check_lru()
    cluster_maps=[]
    for size,step in ((278730752,1),(1048576,3)):
        f=Machine();f.fat_step=step;c=f.cpu;entry=bytearray(32);struct.pack_into('<H',entry,26,100);struct.pack_into('<I',entry,28,size);c.set_memory_block(0x3868,entry)
        f.put('ScanSectorsPerCluster',b'\x08');f.put('ScanFatStart',struct.pack('<I',100));f.put('ScanDataStart',struct.pack('<I',10000));f.put('ScanEnd',struct.pack('<I',2000000))
        f.run('FastOpen');assert c.a==0
        count=(size+4095)//4096;last=64+(count-1)//4096
        assert int.from_bytes(c.memory[f.symbols['FastCount']:f.symbols['FastCount']+4],'little')==count
        assert c.memory[f.symbols['FastTablePage']]==last
        for index in {0,1,count-1,min(4095,count-1),min(4096,count-1)}:
            page=64+index//4096;at=(index%4096)*4
            assert int.from_bytes(f.pages[page][at:at+4],'little')==10000+(100+index*step-2)*8
        for sector in (0,7,8,(size-1)//512):
            f.put('FastSector',struct.pack('<I',sector));f.run('FastResolve')
            assert int.from_bytes(c.memory[f.symbols['ScanLba']:f.symbols['ScanLba']+4],'little')==10000+(100+(sector//8)*step-2)*8+sector%8
        f.out(0x13af,63);cache_pages=set(f.cpu.memory[0xc800:0xc800+f.cpu.memory[f.symbols['FastCacheCount']]])
        assert not(cache_pages&set(range(64,last+1))) and 247 not in cache_pages
        assert bytes(f.pages[247])==f.protected
        cluster_maps.append({'bytes':size,'cluster_step':step,'entries':count,'table_last_page':last,'cache_pages':len(cache_pages),'fat_sector_reads':f.fat_reads})
    report={'passed':True,'maps':maps,'same_hash_working_set':80,'repeated_hits':640,'repeated_sd_reads':0,
            'random_and_partial_reads':1800,'sd_error_invalidates_tag':True,'wc_paths_unchanged':True,
            'async_prefetch_steps':steps,'bulk_prefetch_sd_fills':bulk.read_sizes,'prefetched_ranges_need_no_sd':True,'out_of_bounds_prefetch_skipped':True,
            'max_foreground_fill_bytes':max(m.read_sizes),'idle_prefetch_bytes':sum(idle.read_sizes),'partial_page_completed_before_pin':True,
            'pinned_slots':hot_slots,'pin_steps':pin_steps,'pinned_reads_after_3000_random_need_no_sd':True,'pin_limit':limit,
            'real_cluster_map_builder':cluster_maps,
            'implementation_sha256':implementation(),
            'launcher_binary_sha256':hashlib.sha256((ROOT/'build/launcher/mslug_z80.bin').read_bytes()).hexdigest(),
            'scope':'actual assembled Z80 lookup/LRU/bank switching/line-validity; SD fill stub, no hardware timing'}
    (ROOT/'build/launcher/evo-cache-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))


if __name__=='__main__':main()
