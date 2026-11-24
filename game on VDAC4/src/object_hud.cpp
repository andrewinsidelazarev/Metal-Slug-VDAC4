// SPDX-License-Identifier: MIT
#include "object_hud.h"
#include <cstring>
namespace mslug {
bool ObjectHud::request_pages(ObjectHudIo io,unsigned bank,uint32_t at,const uint16_t* fix,bool bios){
    pages_pending_=false;
    if(bank>=3||!fix||!io.page||!io.empty||(at&3)||at>0x300000||bytes>0x300000-at)return false;
    const bool force=stale(bank,at,bios);
    // Most game frames leave FIX unchanged. Skip both per-cell passes and
    // page scratch initialization when this bank already contains the table.
    if(!force&&!std::memcmp(previous_[bank],fix,sizeof previous_[bank]))return true;
    for(auto& p:pages_)p=0xffffffffu;
    bool ready=true;
    // Request every changed page before touching RAM_CMD. Async misses leave
    // the existing HUD and its shadow intact; the worker can fill all pages.
    for(unsigned i=0;i<40*28;++i){if(!force&&previous_[bank][i]==fix[i])continue;
        unsigned glyph=fix[i]&4095;if(io.empty(io.context,bios,glyph))continue;
        auto& source=pages_[glyph/32];
        if(source==0xffffffffu){if(!io.page(io.context,bios,glyph/32,&source)||source>0x300000-32768||(source&3)){source=0xfffffffeu;ready=false;}}
        else if(source==0xfffffffeu)ready=false;
    }
    pages_pending_=!ready;
    return ready;
}
bool ObjectHud::update(FtCommands& commands,ObjectHudIo io,unsigned bank,uint32_t at,const uint16_t* fix,bool bios,bool fence){
    copies_=zeroes_=0;
    if(!request_pages(io,bank,at,fix,bios))return false;
    const bool force=stale(bank,at,bios);
    if(!force&&!std::memcmp(previous_[bank],fix,sizeof previous_[bank]))return true;
    bool writing=false;
    auto begin=[&](){
        if(!writing&&io.before_write)io.before_write(io.context);
        writing=true;
    };
    valid_[bank]=false;
    if(force){begin();if(!commands.zero(at,bytes)){last_source_=0;last_destination_=at;return false;}++zeroes_;}
    for(unsigned y=0;y<28;++y)for(unsigned x=0;x<40;++x){unsigned i=x*28+y;
        if(!force&&previous_[bank][i]==fix[i])continue;
        unsigned glyph=fix[i]&4095,palette=fix[i]>>12;
        uint32_t to=at+y*8*width+x*8;
        if(io.empty(io.context,bios,glyph)){
            if(force||io.empty(io.context,bios,previous_[bank][i]&4095))continue;
            // Adjacent cleared cells occupy one contiguous span on each scanline.
            unsigned cells=1;
            while(x+cells<40&&io.empty(io.context,bios,fix[i+cells*28]&4095)&&
                  !io.empty(io.context,bios,previous_[bank][i+cells*28]&4095))++cells;
            begin();
            for(unsigned row=0;row<8;++row){
                if(!commands.zero(to+row*width,8*cells)){last_source_=0;last_destination_=to+row*width;return false;}
                ++zeroes_;
            }
            x+=cells-1;
            continue;
        }
        unsigned page=glyph/32;auto& source=pages_[page];
        uint32_t from=source+(glyph&31)*1024+palette*64;
        begin();
        for(unsigned row=0;row<8;++row){
            if(!commands.copy(to+row*width,from+row*8,8)){last_source_=from+row*8;last_destination_=to+row*width;return false;}
            ++copies_;
        }
    }
    if(fence&&(copies_||zeroes_)&&!commands.fence())return false;
    std::memcpy(previous_[bank],fix,sizeof previous_[bank]);bios_[bank]=bios;destinations_[bank]=at;valid_[bank]=true;return true;
}
}
