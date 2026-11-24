// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>

// After the dense GPU directory and its largest supported audio attack table.
struct ScrollBanks {
    static constexpr unsigned offset=1920, group_limit=4, header_bytes=16;
    static constexpr unsigned file_limit=(2048-offset-header_bytes)/2;
    struct Group {
        unsigned route, begin_x, end_x, first, count;
    };
    Group groups[group_limit]{};
    uint32_t files[file_limit]{};
    unsigned count=0;

    bool read(const uint8_t (&header)[2048],uint32_t base,uint32_t extent,uint32_t crc){
        count=0;
        const auto* row=header+offset;
        if(std::memcmp(header+1280,"MSZIP002",8)||std::memcmp(row,"MSCROL01",8))return true;
        const unsigned n=row[12];
        const uint32_t layout=row[8]|(uint32_t(row[9])<<8)|(uint32_t(row[10])<<16)|(uint32_t(row[11])<<24);
        if(layout!=crc||!n||n>group_limit||row[13]||row[14]||row[15]||base%32768||extent<32768)return false;
        unsigned pos=header_bytes,used=0;
        for(unsigned i=0;i<n;++i){
            if(pos+6>2048-offset)return false;
            const unsigned route=row[pos],size=row[pos+1];
            const unsigned begin=row[pos+2]|(row[pos+3]<<8),end=row[pos+4]|(row[pos+5]<<8);
            pos+=6;
            if(route<1||route>3||!begin||begin>=end||end>0x7fff||!size||
               pos+2*size>2048-offset||size>file_limit-used)return false;
            for(unsigned j=0;j<i;++j){
                const auto& g=groups[j];
                if(route==g.route&&begin<g.end_x&&g.begin_x<end)return false;
            }
            groups[i]={route,begin,end,used,size};
            for(unsigned j=0;j<size;++j,pos+=2){
                const unsigned at=unsigned(row[pos]|(row[pos+1]<<8))*32768u;
                if(at>extent-32768)return false;
                for(unsigned k=0;k<j;++k)if(files[used+k]==base+at)return false;
                files[used+j]=base+at;
            }
            used+=size;
        }
        count=n;
        return true;
    }

    // These absolute offsets come from traces of this specific NGPU section.
    // Keeping the extra camera cues in the ELF also covers the deployed DAT.
    void add_recorded_demo_windows(uint32_t base,uint32_t extent,uint32_t crc){
        if(!count||base!=0x01af8000||extent!=0x03630000||crc!=0xe2f34749)return;
        static constexpr uint32_t street[]={
            0x04588000,0x044f0000,0x023a0000,0x04cc0000,0x02900000,0x027a0000,0x02798000
        };
        static constexpr uint32_t crossing[]={0x025c8000,0x028b0000};
        append_demo(620,790,street);
        append_demo(820,1140,crossing);
    }
private:
    template<unsigned N>
    void append_demo(unsigned begin,unsigned end,const uint32_t (&banks)[N]){
        if(count==group_limit)return;
        for(unsigned i=0;i<count;++i){
            const auto& g=groups[i];
            if(g.route==3&&begin<g.end_x&&g.begin_x<end)return;
        }
        const unsigned first=groups[count-1].first+groups[count-1].count;
        if(N>file_limit-first)return;
        std::memcpy(files+first,banks,sizeof banks);
        groups[count++]={3,begin,end,first,N};
    }
};
