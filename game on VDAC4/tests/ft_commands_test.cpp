#include "ft_commands.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
extern "C" {void sim_init(int);void sim_write(uint32_t,const uint8_t*,uint32_t);void sim_read(uint32_t,uint8_t*,uint32_t);int sim_poll(int);int sim_fault(void);}
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"SLOT1 test line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
struct Io {
    unsigned ticks=0,reads=0,writes=0,line_swaps=0;bool stall=false,independent_progress=false;
    static bool read(void* p,uint32_t at,uint32_t* v){auto& self=*static_cast<Io*>(p);++self.reads;if(self.stall&&at==0x3020f8){*v=0;return true;}sim_read(at,reinterpret_cast<uint8_t*>(v),4);if(self.independent_progress&&at==0x3020f8)sim_poll(128);return true;}
    static bool write(void* p,uint32_t at,const uint32_t* words,unsigned count){auto& self=*static_cast<Io*>(p);++self.writes;if(at==0x302054){CHECK(count==1&&*words==1);++self.line_swaps;}sim_write(at,reinterpret_cast<const uint8_t*>(words),count*4);return true;}
    static uint32_t millis(void* p){auto& self=*static_cast<Io*>(p);return self.stall?self.ticks:self.ticks/100;}
    static void yield(void* p){++static_cast<Io*>(p)->ticks;sim_poll(128);}
    static bool alive(void*){return true;}
    mslug::FtCommandIo io(){return {this,read,write,millis,yield,alive};}
};
int main(){
    // A slow consumer still retires this finite packet; the watchdog
    // must continue to detect the same packet when the consumer stops.
    for(bool moving : {false,true}){
        struct Ring {uint32_t rd=0,wr=0,ms=0;bool moving=false;} ring;
        ring.moving=moving;
        mslug::FtCommands batch;
        CHECK(batch.start({&ring,
            [](void* p,uint32_t reg,uint32_t* out){auto& r=*static_cast<Ring*>(p);*out=reg==0x3020fc?r.wr:r.rd;return true;},
            [](void* p,uint32_t reg,const uint32_t* data,unsigned){if(reg==0x3020fc)static_cast<Ring*>(p)->wr=*data;return true;},
            [](void* p){return static_cast<Ring*>(p)->ms;},
            [](void* p){auto& r=*static_cast<Ring*>(p);r.ms+=50;if(r.moving&&r.rd!=r.wr)r.rd=(r.rd+4)&4095;},
            [](void*){return true;}}));
        for(unsigned i=0;i<40;++i)CHECK(batch.copy(0x1000,0x8000,256));
        CHECK(batch.fence()==moving);
        CHECK(moving?(ring.rd==ring.wr&&ring.ms==8000):(ring.rd==0&&ring.ms==2050));
    }
    sim_init(1);Io io;mslug::FtCommands commands;CHECK(commands.start(io.io()));
    std::array<uint8_t,1024> source{},destination{};for(unsigned i=0;i<source.size();++i)source[i]=uint8_t(i*37+(i>>3));
    sim_write(0x10000,source.data(),unsigned(source.size()));
    for(unsigned i=0;i<2000;++i)CHECK(commands.copy(0x100000+(i%32)*1024,0x10000,1024));
    CHECK(commands.fence());
    for(unsigned i=0;i<32;++i){sim_read(0x100000+i*1024,destination.data(),unsigned(destination.size()));CHECK(source==destination);}
    std::array<uint32_t,5000> table{};for(unsigned i=0;i<table.size();++i)table[i]=(i*812u)^(i<<16);
    CHECK(commands.write_memory(0x180000,table.data(),unsigned(sizeof table)));CHECK(commands.fence());
    std::array<uint32_t,5000> check{};sim_read(0x180000,reinterpret_cast<uint8_t*>(check.data()),unsigned(sizeof check));CHECK(table==check);
    unsigned queued_writes=io.writes;CHECK(commands.write_memory(0x190000,table.data(),64));CHECK(io.writes==queued_writes);
    CHECK(commands.kick()&&io.writes>queued_writes);CHECK(commands.fence());
    io.independent_progress=true;unsigned slept=io.ticks;
    CHECK(commands.write_memory(0x190000,table.data(),64)&&commands.fence());CHECK(io.ticks==slept);io.independent_progress=false;
    std::array<uint32_t,16> kicked{};sim_read(0x190000,reinterpret_cast<uint8_t*>(kicked.data()),64);CHECK(!std::memcmp(kicked.data(),table.data(),64));
    CHECK(!commands.write_memory(3,table.data(),4)&&!commands.write_memory(0x2ffffc,table.data(),8)&&!commands.write_memory(0,table.data(),3));
    CHECK(!commands.copy(3,0x10000,1024)&&!commands.copy(0x100000,0x10001,1024)&&!commands.copy(0x2ffffc,0x10000,8));
    const uint32_t shape[]={0x01010000,0x08002020,0x40000000};sim_write(0x20000,reinterpret_cast<const uint8_t*>(shape),sizeof shape);
    CHECK(commands.begin());const uint32_t prefix[]={0x26000007,0x1f000001};CHECK(commands.words(prefix,2));
    CHECK(commands.append(0x20000,sizeof shape,17*16,-9*16));CHECK(commands.swap());
    uint32_t dl[12]{};sim_read(0x300000,reinterpret_cast<uint8_t*>(dl),sizeof dl);
    const uint32_t expected[]={0x26000007,0x1f000001,0x2b000110,0x2c01ff70,0x01010000,0x08002020,0x40000000,0x2b000000,0x2c000000,0};
    CHECK(!std::memcmp(dl,expected,sizeof expected));
    CHECK(!commands.append(0x2ffffc,8)&&!commands.append(0x20001,4)&&!commands.append(0x20000,4,65536,0));
    unsigned before=io.writes;CHECK(commands.begin());CHECK(commands.words(prefix,2));
    for(unsigned i=0;i<200;++i)CHECK(commands.append(0x20000,sizeof shape,int(i)*16-1600,0));
    CHECK(commands.swap());CHECK(io.writes-before<=24);
    CHECK(io.line_swaps==2);
    std::printf("SLOT1 batch: 200 object programs, %u bus writes\n",io.writes-before);
    // These coefficients must be produced by the real BL616 interpreter,
    // rather than by matrix code in the game. SETMATRIX emits F..A.
    auto matrix=[&](const std::array<uint32_t,6>& want){
        CHECK(commands.set_matrix());CHECK(commands.swap());
        std::array<uint32_t,6> got{};sim_read(0x300000,reinterpret_cast<uint8_t*>(got.data()),24);
        if(got!=want){for(auto w:got)std::fprintf(stderr,"%08X ",w);std::fprintf(stderr,"\n");}CHECK(got==want);
    };
    CHECK(commands.begin());CHECK(commands.load_identity());
    CHECK(commands.scale(2*65536,2*65536));
    matrix({0x1a000000,0x19000080,0x18000000,0x17000000,0x16000000,0x15000080});
    CHECK(commands.begin());CHECK(commands.load_identity());
    CHECK(commands.translate(32*65536,16*65536));
    matrix({0x1afff000,0x19000100,0x18000000,0x17ffe000,0x16000000,0x15000100});
    CHECK(commands.begin());CHECK(commands.load_identity());
    CHECK(commands.scale(-65536,65536));
    matrix({0x1a000000,0x19000100,0x18000000,0x17000000,0x16000000,0x1501ff00});
    CHECK(commands.begin());CHECK(commands.load_identity());CHECK(commands.rotate(16384));
    // The quarter-turn sine is 65534 in EVE's table: +255 and -256 after
    // the signed >>8 conversion into bitmap coefficients.
    matrix({0x1a000000,0x19000000,0x1801ff00,0x17000000,0x160000ff,0x15000000});
    CHECK(!commands.scale(0,65536)&&!commands.scale(65536,0));
    // External INFLATE as the launcher streams it (REG_CMDB_WRITE), then the
    // producer takes the ring back: a good stream needs no recovery.
    std::array<uint8_t,64> plain{};for(unsigned i=0;i<plain.size();++i)plain[i]=uint8_t(i*13);
    // zlib stream of `plain` (stored block), padded to a dword
    std::array<uint8_t,76> z{0x78,0x01,0x01,64,0,0xbf,0xff};std::memcpy(z.data()+7,plain.data(),64);
    {
        uint32_t a=1,b=0;for(auto c:plain){a=(a+c)%65521;b=(b+a)%65521;}const uint32_t adler=(b<<16)|a;
        z[71]=uint8_t(adler>>24);z[72]=uint8_t(adler>>16);z[73]=uint8_t(adler>>8);z[74]=uint8_t(adler);
    }
    const uint32_t head[]={0xffffff22,0x1a0000};
    auto stream=[&](unsigned bytes){
        sim_write(0x302578,reinterpret_cast<const uint8_t*>(head),sizeof head);
        sim_write(0x302578,z.data(),bytes);
        for(unsigned i=0;i<20;++i)sim_poll(128);
    };
    auto inflated=[&](){std::array<uint8_t,64> got{};sim_read(0x1a0000,got.data(),64);return got==plain;};
    {
        CHECK(commands.fence());
        sim_write(0x1a0000,std::array<uint8_t,64>{}.data(),64);
        stream(76);
        CHECK(!sim_fault()&&commands.resync()&&inflated());
        mslug::FtCommands::Recovery seen;CHECK(commands.recover(seen)&&!seen.reset);
    }
    // The board's case: the loader gives up half way through the stream. BL616
    // waits inside INFLATE for the rest and the ring looks drained (READ ==
    // WRITE, no fault). The next INFLATE then continues the old stream and
    // faults, as try=1 -> try=2 did on the board; a reset first avoids it.
    {
        CHECK(commands.fence());
        stream(36);
        uint32_t rd=0,wr=0;sim_read(0x3020f8,reinterpret_cast<uint8_t*>(&rd),4);sim_read(0x3020fc,reinterpret_cast<uint8_t*>(&wr),4);
        CHECK(rd==wr&&rd!=0xfff&&!sim_fault());
        stream(76);
        CHECK(sim_fault());
        mslug::FtCommands::Recovery seen;CHECK(commands.recover(seen)&&seen.reset&&seen.failed_read==0xfff);
        stream(36);
        CHECK(!sim_fault());
        CHECK(commands.recover(seen,true)&&seen.reset&&seen.failed_read!=0xfff&&seen.failed_read==seen.failed_write);
        sim_write(0x1a0000,std::array<uint8_t,64>{}.data(),64);
        stream(76);
        CHECK(!sim_fault()&&commands.resync()&&inflated());
        std::puts("SLOT1 abandoned INFLATE: no reset faults the next stream, a forced reset lets it through");
    }
    // A damaged stream (SPI or Evo trouble on the way) faults BL616:
    // REG_CMD_READ stays 0xFFF, resync refuses, recover restarts the
    // coprocessor from an empty ring and the producer works again.
    {
        CHECK(commands.fence());
        const uint32_t bad[]={0xffffff22,0x1a0000,0xffffffffu,0xffffffffu,0xffffffffu,0xffffffffu};
        sim_write(0x302578,reinterpret_cast<const uint8_t*>(bad),sizeof bad);
        for(unsigned i=0;i<20&&!sim_fault();++i)sim_poll(128);
        CHECK(sim_fault());
        uint32_t rd=0;sim_read(0x3020f8,reinterpret_cast<uint8_t*>(&rd),4);CHECK(rd==0xfff);
        CHECK(!commands.resync());
        CHECK(!commands.copy(0x100000,0x10000,1024)); // a failed producer refuses until recovered
        mslug::FtCommands::Recovery seen;
        CHECK(commands.recover(seen));
        CHECK(seen.reset&&seen.failed_read==0xfff&&seen.read==0&&seen.write==0&&!sim_fault());
        std::array<uint8_t,1024> fresh{};for(unsigned i=0;i<fresh.size();++i)fresh[i]=uint8_t(i*7+1);
        sim_write(0x11000,fresh.data(),unsigned(fresh.size()));
        CHECK(commands.copy(0x104000,0x11000,1024)&&commands.fence());
        sim_read(0x104000,destination.data(),unsigned(destination.size()));CHECK(destination==fresh);
        CHECK(commands.begin()&&commands.words(prefix,2)&&commands.swap());
        uint32_t after[2]{};sim_read(0x300000,reinterpret_cast<uint8_t*>(after),sizeof after);
        CHECK(after[0]==prefix[0]&&after[1]==prefix[1]);
        std::puts("SLOT1 external INFLATE: good stream resynced, faulted stream recovered by REG_CPURESET");
    }
    CHECK(commands.copy(0x100000,0x10000,1024));io.stall=true;CHECK(!commands.fence());
    std::puts("SLOT1 actual BL616: resident programs, MEMCPY, hardware scale/reflection/rotation/translation, FIFO wrap and fence passed");
}
