#include "object_hud.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>
extern "C" {void sim_init(int);void sim_write(uint32_t,const uint8_t*,uint32_t);void sim_read(uint32_t,uint8_t*,uint32_t);int sim_poll(int);}
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"GPU HUD line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
struct Io {
    unsigned ticks=0,writes=0,pages=0,fail_page=999;
    unsigned write_begins=0,pages_at_write=0;
    static bool read(void*,uint32_t at,uint32_t* v){sim_read(at,reinterpret_cast<uint8_t*>(v),4);return true;}
    static bool write(void* p,uint32_t at,const uint32_t* v,unsigned n){++static_cast<Io*>(p)->writes;sim_write(at,reinterpret_cast<const uint8_t*>(v),n*4);return true;}
    static uint32_t now(void* p){return static_cast<Io*>(p)->ticks/100;}
    static void yield(void* p){++static_cast<Io*>(p)->ticks;sim_poll(128);}
    static bool alive(void*){return true;}
    static bool page(void* p,bool bios,unsigned n,uint32_t* at){auto& s=*static_cast<Io*>(p);++s.pages;if(n==s.fail_page)return false;CHECK(n<2);*at=(bios?0x180000:0x100000)+n*32768;return true;}
    static bool empty(void*,bool,unsigned glyph){return glyph==255;}
    static void before_write(void* p){auto& s=*static_cast<Io*>(p);++s.write_begins;s.pages_at_write=s.pages;}
    mslug::FtCommandIo commands(){return {this,read,write,now,yield,alive};}
    mslug::ObjectHudIo hud(){return {this,page,empty,before_write};}
};
uint8_t pen(bool bios,unsigned glyph,unsigned palette,unsigned x,unsigned y){unsigned p=(glyph+x*5+y*3+unsigned(bios))&15;return uint8_t(p?palette*16+p:0);}
void verify(uint32_t at,const std::array<uint16_t,1120>& fix,bool bios){
    std::vector<uint8_t> actual(mslug::ObjectHud::bytes);sim_read(at,actual.data(),unsigned(actual.size()));
    for(unsigned x=0;x<320;++x)for(unsigned y=0;y<224;++y){unsigned value=fix[(x/8)*28+y/8],glyph=value&4095;
        uint8_t expected=glyph==255?0:pen(bios,glyph,value>>12,x&7,y&7);CHECK(actual[y*320+x]==expected);}
}
int main(){
    sim_init(1);Io io;mslug::FtCommands commands;CHECK(commands.start(io.commands()));
    for(unsigned bios=0;bios<2;++bios)for(unsigned page=0;page<2;++page){std::vector<uint8_t> source(32768);
        for(unsigned glyph=0;glyph<32;++glyph)for(unsigned pal=0;pal<16;++pal)for(unsigned y=0;y<8;++y)for(unsigned x=0;x<8;++x)
            source[glyph*1024+pal*64+y*8+x]=pen(bios!=0,page*32+glyph,pal,x,y);
        sim_write((bios?0x180000:0x100000)+page*32768,source.data(),unsigned(source.size()));}
    static mslug::ObjectHud hud;std::array<uint16_t,1120> fix;fix.fill(255);
    fix[0]=1;fix[9*28+2]=uint16_t(2|(3<<12));fix[39*28+27]=uint16_t(33|(15<<12));
    unsigned before_request=io.writes;
    CHECK(hud.request_pages(io.hud(),0,0x40000,fix.data(),false));
    CHECK(io.pages==2&&io.writes==before_request&&!io.write_begins&&!hud.pages_pending());io.pages=0;
    CHECK(hud.update(commands,io.hud(),0,0x40000,fix.data(),false));CHECK(hud.copies()==24&&hud.zeroes()==1&&io.pages==2);verify(0x40000,fix,false);
    CHECK(io.write_begins==1&&io.pages_at_write==2);
    unsigned before=io.writes;io.pages=0;
    CHECK(hud.update(commands,io.hud(),0,0x40000,fix.data(),false));CHECK(!hud.copies()&&!hud.zeroes()&&!io.pages&&io.writes==before);
    CHECK(io.write_begins==1);
    fix[0]=255;fix[9*28+2]=uint16_t(2|(7<<12));fix[20*28+10]=uint16_t(31|(2<<12));
    CHECK(hud.update(commands,io.hud(),0,0x40000,fix.data(),false));CHECK(hud.copies()==16&&hud.zeroes()==8);verify(0x40000,fix,false);
    CHECK(io.write_begins==2);
    CHECK(hud.update(commands,io.hud(),0,0x40000,fix.data(),true));CHECK(hud.zeroes()==1);verify(0x40000,fix,true);
    CHECK(hud.update(commands,io.hud(),1,0x60000,fix.data(),false));verify(0x60000,fix,false);
    CHECK(hud.update(commands,io.hud(),1,0x80000,fix.data(),false));CHECK(hud.zeroes()==1);verify(0x80000,fix,false);
    io.fail_page=1;before=io.writes;const unsigned begun=io.write_begins;
    CHECK(!hud.update(commands,io.hud(),2,0xa0000,fix.data(),false));CHECK(io.writes==before&&io.write_begins==begun);
    io.fail_page=999;CHECK(hud.update(commands,io.hud(),2,0xa0000,fix.data(),false));verify(0xa0000,fix,false);
    fix[28]=uint16_t(19|(7<<12));before=io.writes;
    CHECK(hud.update(commands,io.hud(),2,0xa0000,fix.data(),false,false));CHECK(io.writes==before);
    CHECK(io.write_begins==begun+2);
    CHECK(commands.kick()&&io.writes>before);
    CHECK(commands.fence());verify(0xa0000,fix,false);
    for(unsigned x=2;x<7;++x)fix[x*28+1]=2;
    CHECK(hud.update(commands,io.hud(),2,0xa0000,fix.data(),false));
    for(unsigned x=2;x<7;++x)fix[x*28+1]=uint16_t(255|(7<<12));
    CHECK(hud.update(commands,io.hud(),2,0xa0000,fix.data(),false));
    CHECK(hud.zeroes()==8&&!hud.copies());verify(0xa0000,fix,false);
    before=io.writes;const unsigned before_blank=io.write_begins;
    fix[2*28+1]=uint16_t(255|(3<<12));
    CHECK(hud.update(commands,io.hud(),2,0xa0000,fix.data(),false));
    CHECK(io.writes==before&&io.write_begins==before_blank);verify(0xa0000,fix,false);
    CHECK(!hud.update(commands,io.hud(),3,0x40000,fix.data(),false));CHECK(!hud.update(commands,io.hud(),0,0x2f0000,fix.data(),false));
    CHECK(!commands.zero(3,4)&&!commands.zero(0x2ffffc,8));
    std::puts("Actual BL616 HUD: prepared font pages -> MEMCPY/MEMZERO -> persistent surface; changed cells only, warm frame zero bus writes, bank/source switches and recovery passed");
}
