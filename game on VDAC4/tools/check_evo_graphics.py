"""Execute assembled E6/ReadAt/cache code with TS DMA and SD endpoint models."""
import hashlib,json,struct
from check_evo_cache import Machine,pattern,ROOT

class Graphics(Machine):
    def __init__(self,ft_cfg=1):
        self.ft_cfg=ft_cfg;self.blocked=0
        self.dma={};self.spi=[];self.ramg=bytearray(3*1024*1024);self.transfers=[];self.replies=[]
        super().__init__()
        self.cpu.set_input_callback(lambda port:0)
        self.hooks={'FtOn':self.spi.clear,'FtOff':lambda:None,'Proto_Send':self.reply,'WaitLong':self.ack}
        self.put('WadMapped',b'\1')
    def reply(self):
        c=self.cpu;self.replies.append((c.a,bytes(c.memory[c.hl:c.hl+c.bc])))
        c.af&=0xfffe
    def ack(self):
        assert self.cpu.a==0xf7;self.put('ProtoBuf',b'\1');self.put('ProtoRxLen',b'\1\0');self.cpu.af&=0xfffe
    def out(self,port,value):
        super().out(port,value)
        if port&255==0x57:self.spi.append(value)
        if port in (0x1aaf,0x1baf,0x1caf,0x1daf,0x1eaf,0x1faf,0x26af,0x28af):self.dma[port]=value
        if port==0x27af:
            d=self.dma;n=(d[0x26af]+1)*2*(d[0x28af]+1)
            source=d[0x1aaf]|d[0x1baf]<<8;page=d[0x1caf]
            data=bytes(self.cpu.memory[0xc000+source:0xc000+source+n]) if page==self.page else bytes(self.pages[page][source:source+n])
            assert len(data)==n
            if value==1:
                dest=d[0x1daf]|d[0x1eaf]<<8;dp=d[0x1faf];assert dp!=247
                if dp==self.page:self.cpu.set_memory_block(0xc000+dest,data)
                else:self.pages[dp][dest:dest+n]=data
            else:
                assert value==0x82 and len(self.spi)==3
                at=((self.spi[0]&0x3f)<<16)|(self.spi[1]<<8)|self.spi[2]
                assert at+n<=len(self.ramg)
                if self.ft_cfg&4:self.blocked+=1
                else:self.ramg[at:at+n]=data
                self.transfers.append((at,n))
    def request(self,offset,to,size,delivered=True):
        self.put('ProtoBuf',struct.pack('<HIIH',123,offset,to,size));self.put('ProtoRxLen',struct.pack('<H',12));self.run('ServeGraphics')
        assert self.replies[-1]==(0x77,b'{\0\0')
        if delivered:assert self.ramg[to:to+size]==pattern(offset//512,size//512)
        else:assert self.ramg[to:to+size]==bytes(size) and self.blocked
        assert bytes(self.pages[247])==self.protected

def main():
    m=Graphics();rows=[]
    for offset,to,size in ((4096,65536,512),(3584,0x20000,8192),(65536,0x2f0000,32768),(512,0x2ff000,4096)):
        before=m.reads;m.request(offset,to,size);cold=m.reads-before
        before=m.reads;m.request(offset,to,size);assert m.reads==before
        rows.append({'offset':offset,'RAM_G':to,'bytes':size,'cold_SD_fills':cold,'repeat_SD_fills':0})
    assert all(n<=16384 and n%512==0 for at,n in m.transfers)
    warm=Graphics();offset=0x40000
    for page in (offset,offset+16384):
        warm.put('ProtoBuf',struct.pack('<HIH',123,page,16384));warm.put('ProtoRxLen',struct.pack('<H',8));warm.run('ServeGraphics')
        assert warm.replies[-1]==(0x77,b'{\0\0') and not warm.transfers
    assert warm.read_sizes==[16384,16384]
    warm.request(offset,0x10000,32768)
    assert warm.read_sizes==[16384,16384] and warm.transfers==[(0x10000,16384),(0x14000,16384)]
    blocked=Graphics(ft_cfg=5);blocked.request(4096,65536,512,delivered=False)
    blocked.ft_cfg=1;blocked.request(4096,65536,512)
    report={'passed':True,'cases':rows,'DMA_transfers':len(m.transfers),'wc_F7_unchanged':True,
            'warm_32k_sd_fills':warm.read_sizes,'warm_32k_dma_chunks':[n for _,n in warm.transfers],
            'sd_reads_during_warm_dma':0,
            'FT_CFG_5_E6_success_without_delivery_reproduced':True,'FT_CFG_1_restores_delivery':True,
            'launcher_sha256':hashlib.sha256((ROOT/'build/launcher/mslug_z80.bin').read_bytes()).hexdigest(),
            'scope':'actual assembled E6, FastReadAt, LRU, TS DMA register programming and protocol; modeled SD/DMA endpoints, no hardware timing'}
    (ROOT/'build/launcher/evo-graphics-report.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8');print(json.dumps(report,indent=2))
if __name__=='__main__':main()
