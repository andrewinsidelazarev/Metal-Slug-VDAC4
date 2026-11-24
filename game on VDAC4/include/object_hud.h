// SPDX-License-Identifier: MIT
#pragma once
#include "ft_commands.h"
namespace mslug {
struct ObjectHudIo {
    void* context;
    bool (*page)(void*,bool bios,unsigned page,uint32_t* ramg);
    bool (*empty)(void*,bool bios,unsigned glyph);
    void (*before_write)(void*)=nullptr;
};
// Native FIX is a persistent GPU surface. Changed cells are copied by BL616
// from prepared font pages. The ESP never constructs the surface's texels.
class ObjectHud {
public:
    static constexpr unsigned width=320,height=224,bytes=width*height;
    bool request_pages(ObjectHudIo io,unsigned bank,uint32_t destination,const uint16_t* fix,bool bios);
    bool update(FtCommands& commands,ObjectHudIo io,unsigned bank,uint32_t destination,const uint16_t* fix,bool bios,bool fence=true);
    unsigned copies()const{return copies_;}
    unsigned copied_bytes()const{return copies_*8;}
    unsigned zeroes()const{return zeroes_;}
    bool pages_pending()const{return pages_pending_;}
    uint32_t last_source() const{return last_source_;}
    uint32_t last_destination() const{return last_destination_;}
private:
    uint16_t previous_[3][40*28]{};
    uint32_t pages_[128]{};
    bool valid_[3]{},bios_[3]{};
    uint32_t destinations_[3]{};
    unsigned copies_=0,zeroes_=0;
    uint32_t last_source_=0,last_destination_=0;
    bool pages_pending_=false;
    bool stale(unsigned bank,uint32_t at,bool bios)const{return !valid_[bank]||bios_[bank]!=bios||destinations_[bank]!=at;}
};
}
