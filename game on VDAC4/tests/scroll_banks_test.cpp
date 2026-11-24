#include "transition_banks.h"
#include <cassert>
#include <cstdio>
#include <cstring>

static unsigned word(const uint8_t* p){
    return p[0]|unsigned(p[1])<<8|unsigned(p[2])<<16|unsigned(p[3])<<24;
}

int main(int argc,char** argv){
    assert(argc==3||argc==4);
    for(int which=1;which<argc;++which){
        uint8_t header[2048];
        auto* file=std::fopen(argv[which],"rb");
        assert(file&&std::fread(header,1,sizeof header,file)==sizeof header);
        std::fclose(file);
        const auto* section=header+64+9*32;
        const unsigned base=word(section+16),size=word(section+20),crc=word(section+24);
        ScrollBanks plan;
        assert(plan.read(header,base,size,crc));
        if(which==1){assert(plan.count==0);continue;}
        assert((plan.count==2||plan.count==3)&&plan.groups[0].route==3&&plan.groups[1].route==2);
        if(argc==4)assert(plan.count==unsigned(which));

        uint8_t damaged[2048];
        auto reset=[&](){std::memcpy(damaged,header,sizeof damaged);return damaged+ScrollBanks::offset+16;};
        auto rejected=[&](){assert(!plan.read(damaged,base,size,crc)&&!plan.count);};
        auto* row=reset();row[0]=7;rejected();
        row=reset();row[1]=255;rejected();
        row=reset();std::memcpy(row+4,row+2,2);rejected();
        row=reset();std::memcpy(row+8,row+6,2);rejected();
        row=reset();row[6]=row[7]=255;rejected();
        row=reset();
        auto* next=row+6+2*row[1];
        next[0]=row[0];std::memcpy(next+2,row+2,4);rejected();
        reset();assert(!plan.read(damaged,base,size,crc^1));
        assert(plan.read(header,base,size,crc));

        const unsigned stored=plan.count;
        plan.add_recorded_demo_windows(base,size,crc^1);
        assert(plan.count==stored);
        TransitionBanks full;
        assert(full.read(header,base,size,crc));
        plan=full.scroll;
        assert(plan.count==4&&plan.groups[2].first==38&&plan.groups[3].first==45);
        assert(plan.groups[3].count==2&&plan.files[45]==0x025c8000&&plan.files[46]==0x028b0000);
        plan.add_recorded_demo_windows(base,size,crc);
        assert(plan.count==4);
        // Pausing the camera before the threshold must not consume the cue.
        uint8_t ram[65536]{};SceneEntry state;ram[0xfdaf]=2;
        auto observe=[&](unsigned tick,unsigned x){
            ram[0x6f50]=uint8_t(x>>8);ram[0x6f51]=uint8_t(x);
            return state.observe(ram,0,0,0,tick,plan);
        };
        const auto& mission=plan.groups[1];
        for(unsigned tick=1;tick<1500;++tick)assert((observe(tick,mission.begin_x-1)&7)!=5);
        auto cue=observe(1500,mission.begin_x);assert((cue&7)==5&&(cue>>3)==1500);
        assert(observe(1501,mission.end_x-1)==cue);
        assert(observe(1502,mission.end_x)==0);
        const auto& late=plan.groups[2];
        assert(late.route==3&&late.count==7);
        assert(observe(1503,late.begin_x)==0);
        ram[0xfdaf]=1;assert(observe(1504,0)==0);
        assert((state.observe(ram,0x90,0x150,0,1505,plan)&7)==3);
        assert((observe(1506,late.begin_x-1)&7)!=6);
        cue=observe(1507,late.begin_x);assert((cue&7)==6&&(cue>>3)==1507);
        assert(observe(1508,late.end_x-1)==cue);
        assert(observe(1509,late.end_x)==0);
        assert(observe(1510,late.begin_x)==0);
        const auto& crossing=plan.groups[3];
        assert(observe(1511,crossing.begin_x-1)==0);
        cue=observe(1512,crossing.begin_x);assert((cue&7)==7&&(cue>>3)==1512);
        assert(observe(1513,crossing.end_x-1)==cue);
        assert(state.observe(ram,384,0xffff,1514,1514,plan)==cue);
        auto stopped=state;
        assert(stopped.observe(ram,289,0xffff,1514,1705,plan)==cue);
        assert(stopped.observe(ram,288,0xffff,1514,1706,plan)==0);
        auto title=state;
        assert(title.observe(ram,0,0xffff,1514,1515,plan)==0);
        assert(observe(1515,crossing.end_x)==0);
        assert(observe(1516,crossing.begin_x)==0);
    }
    std::puts("Verified legacy DAT, scroll table validation, camera thresholds and lease release");
}
