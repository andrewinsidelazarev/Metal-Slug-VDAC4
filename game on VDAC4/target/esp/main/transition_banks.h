// SPDX-License-Identifier: MIT
#pragma once
#include "scroll_banks.h"
#include <atomic>
#include <cstdint>
#include <cstring>

struct TransitionBanks {
    static constexpr unsigned table_offset=1104, bank_bytes=32768, limit=(1280-table_offset-20)/2;
    ScrollBanks scroll;
    unsigned demo_count=0, start_count=0, follow_count=0, route_count=0, mission_count=0, common_count=0;
    uint32_t files[limit]{};

    bool read(const uint8_t (&header)[2048], uint32_t base, uint32_t extent, uint32_t crc) {
        demo_count=start_count=follow_count=route_count=mission_count=common_count=0;
        scroll.count=0;
        const auto* row=header+table_offset;
        const bool extra=!std::memcmp(row,"MSCUT002",8);
        if(!extra&&std::memcmp(row,"MSCUT001",8))return true;
        const unsigned demo=row[8], start=row[9], route=extra?row[16]:0, mission=extra?row[17]:0;
        const unsigned total=demo+start+route+mission;
        const uint32_t layout=row[12]|(uint32_t(row[13])<<8)|(uint32_t(row[14])<<16)|(uint32_t(row[15])<<24);
        if(!demo||!start||total>(extra?limit:48)|| (extra&&(!route||!mission||row[18]>route||row[19])) ||row[10]>=demo||row[11]||layout!=crc||
           base%bank_bytes||extent<bank_bytes)return false;
        for(unsigned i=0;i<total;++i){
            const auto* entry=row+(extra?20:16)+2*i;
            const unsigned offset=(entry[0]|(unsigned(entry[1])<<8))*bank_bytes;
            if(offset>extent-bank_bytes)return false;
            files[i]=base+offset;
            const unsigned first=i<demo?0:i<demo+start?demo:i<demo+start+route?demo+start:demo+start+route;
            for(unsigned j=first;j<i;++j)if(files[j]==files[i])return false;
        }
        demo_count=demo;start_count=start;follow_count=row[10];route_count=route;mission_count=mission;common_count=extra?row[18]:0;
        if(!scroll.read(header,base,extent,crc))return false;
        scroll.add_recorded_demo_windows(base,extent,crc);
        return true;
    }
};

// Both attract routes decrement the 0x0FA2 timer every other game tick.
struct AttractReturn {
    static constexpr unsigned threshold=384;
    static constexpr unsigned audit_ticks=2*threshold+170;
    unsigned previous=0;
    uint32_t cue=0;
    uint32_t observe(unsigned mode,unsigned timer,unsigned next_timer,uint32_t tick){
        if(mode!=1){previous=0;return cue=0;}
        // Give the renderer time to present the return before releasing its banks.
        if(cue&&tick-cue>=2*threshold+320)cue=0;
        if(next_timer==0xffff&&previous==threshold+1&&timer==threshold)cue=tick;
        previous=timer;
        return cue;
    }
};
// The native title selects the second attract route before it starts its
// 0x90 intro. In play mode leave the initial player setup the Evo channel.
struct SceneEntry {
    unsigned previous_mode=0;
    bool second_route=false, route_armed=false;
    uint32_t last_return=0;
    uint32_t entered=0, cue=0;
    unsigned kind=0, route=0, used_groups=0;
    uint32_t observe(const uint8_t* ram,unsigned timer,unsigned next_timer,uint32_t returning,uint32_t tick,const ScrollBanks& plan){
        const unsigned mode=ram[0xfdaf];
        if(mode!=previous_mode){
            entered=tick;cue=0;kind=0;route=0;used_groups=0;last_return=0;second_route=false;route_armed=(mode==1);
        }
        // Alternate demos after each completed countdown, just as the game
        // alternates the two routes. The title timer also passes 0x90 in play.
        if(mode==1&&returning&&returning!=last_return){
            last_return=returning;second_route=!second_route;route_armed=true;
            // A return cue predicts the title hundreds of ticks ahead.
            // Stop arming street windows, but keep the one still on screen.
            route=used_groups=0;
        }
        if(route_armed&&!returning&&timer==0x90&&next_timer>=0x150&&next_timer<=0x178){
            cue=tick;kind=second_route?1:3;route=kind;route_armed=false;
        }
        if(mode==2&&tick-entered==80){cue=tick;kind=2;route=kind;}
        if(kind<4&&cue&&tick-cue>=(kind==2?450u:500u)){cue=0;kind=0;}
        const unsigned x=(unsigned(ram[0x6f50])<<8)|ram[0x6f51];
        if(kind>=4){
            const auto& group=plan.groups[kind-4];
            // Even if the camera stops here, leave three quarters of the
            // return countdown (at two logic ticks per timer unit) for the title.
            const bool title_due=returning&&(timer==0||tick-returning>=AttractReturn::threshold/2);
            if(x<group.begin_x||x>=group.end_x||title_due){kind=0;cue=0;}
        }
        for(unsigned i=0;route&&i<plan.count;++i){
            const auto& group=plan.groups[i];
            if((used_groups&(1u<<i))||group.route!=route||x<group.begin_x||x>=group.end_x)continue;
            used_groups|=1u<<i;
            cue=tick;kind=4+i;
            break;
        }
        previous_mode=mode;
        return cue?(cue<<3)|kind:0;
    }
};
extern std::atomic<uint32_t> ms_scene_entry;
extern TransitionBanks ms_transition_banks;
extern std::atomic<uint32_t> ms_attract_return;
