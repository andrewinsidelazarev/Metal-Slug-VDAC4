"""Small read-only Z80 ROM listing helper for the sound driver analysis."""
from prepare_roms import ROOT

def listing(start,end):
    data=(ROOT/'build/roms/201-m1.m1').read_bytes();pc=start
    r=['B','C','D','E','H','L','(HL)','A'];rp=['BC','DE','HL','SP'];cc=['NZ','Z','NC','C','PO','PE','P','M']
    while pc<end:
        at=pc
        def byte():
            nonlocal pc
            v=data[pc];pc+=1;return v
        def word():return byte()|(byte()<<8)
        def rel():
            v=byte();return f'{(pc+(v if v<128 else v-256))&65535:04X}'
        op=byte();prefix=''
        if op in (0xdd,0xfd):prefix='IX' if op==0xdd else 'IY';op=byte()
        x,y,z=op>>6,(op>>3)&7,op&7;p,q=y>>1,y&1
        rr=r.copy();pp=rp.copy()
        if prefix:
            rr[4:7]=[prefix+'H',prefix+'L','('+prefix+')'];pp[2]=prefix
            if (x==1 and (y==6 or z==6) and op!=0x76) or (x==2 and z==6) or (x==0 and y==6 and z in (4,5,6)):
                d=byte();rr[6]=f'({prefix}{d if d<128 else d-256:+d})'
        m='?'
        if op==0xed:
            e=byte();a,b,c=e>>6,(e>>3)&7,e&7
            if a==1:
                if c==0:m=f'IN {r[b]},(C)'
                elif c==1:m=f'OUT (C),{r[b]}'
                elif c==2:m=f'{"ADC" if b&1 else "SBC"} HL,{rp[b>>1]}'
                elif c==3:
                    v=word();m=f'LD {rp[b>>1]},({v:04X})' if b&1 else f'LD ({v:04X}),{rp[b>>1]}'
                elif c==4:m='NEG'
                elif c==5:m='RETI' if b==1 else 'RETN'
                elif c==6:m=f'IM {b}'
                else:m=['LD I,A','LD R,A','LD A,I','LD A,R','RRD','RLD','NOP','NOP'][b]
            elif a==2:m=['LDI','CPI','INI','OUTI','LDD','CPD','IND','OUTD','LDIR','CPIR','INIR','OTIR','LDDR','CPDR','INDR','OTDR'][(b-4)*4+c] if b>=4 and c<4 else '?'
        elif op==0xcb:
            e=byte();a,b,c=e>>6,(e>>3)&7,e&7;m=(['RLC','RRC','RL','RR','SLA','SRA','SLL','SRL'][b]+' '+rr[c]) if a==0 else f'{["","BIT","RES","SET"][a]} {b},{rr[c]}'
        elif x==0:
            if z==0:m=['NOP',"EX AF,AF'",'DJNZ '+rel() if y==2 else '', 'JR '+rel() if y==3 else ''][y] if y<4 else f'JR {cc[y-4]},{rel()}'
            elif z==1:m=f'LD {pp[p]},{word():04X}' if not q else f'ADD {pp[2]},{pp[p]}'
            elif z==2:
                dest=['(BC)','(DE)',f'({word():04X})' if p>=2 else '', ''][p] if p<2 else f'({word():04X})'
                reg=pp[2] if p==2 else 'A';m=f'LD {reg},{dest}' if q else f'LD {dest},{reg}'
            elif z==3:m=f'{"DEC" if q else "INC"} {pp[p]}'
            elif z==4:m=f'INC {rr[y]}'
            elif z==5:m=f'DEC {rr[y]}'
            elif z==6:m=f'LD {rr[y]},{byte():02X}'
            else:m=['RLCA','RRCA','RLA','RRA','DAA','CPL','SCF','CCF'][y]
        elif x==1:m='HALT' if op==0x76 else f'LD {rr[y]},{rr[z]}'
        elif x==2:m=f'{["ADD A,","ADC A,","SUB ","SBC A,","AND ","XOR ","OR ","CP "][y]}{rr[z]}'
        else:
            if z==0:m=f'RET {cc[y]}'
            elif z==1:
                m=f'POP {[pp[0],pp[1],pp[2],"AF"][p]}' if not q else ['RET','EXX',f'JP ({pp[2]})',f'LD SP,{pp[2]}'][p]
            elif z==2:m=f'JP {cc[y]},{word():04X}'
            elif z==3:
                if y==0:m=f'JP {word():04X}'
                elif y==2:m=f'OUT ({byte():02X}),A'
                elif y==3:m=f'IN A,({byte():02X})'
                else:m={4:f'EX (SP),{pp[2]}',5:'EX DE,HL',6:'DI',7:'EI'}.get(y,'?')
            elif z==4:m=f'CALL {cc[y]},{word():04X}'
            elif z==5:m=f'PUSH {[pp[0],pp[1],pp[2],"AF"][p]}' if not q else f'CALL {word():04X}' if p==0 else '?'
            elif z==6:m=f'{["ADD A,","ADC A,","SUB ","SBC A,","AND ","XOR ","OR ","CP "][y]}{byte():02X}'
            else:m=f'RST {y*8:02X}'
        print(f'{at:04X} {data[at:pc].hex():12} {m}')

if __name__=='__main__':
    import sys
    listing(int(sys.argv[1],16),int(sys.argv[2],16))
