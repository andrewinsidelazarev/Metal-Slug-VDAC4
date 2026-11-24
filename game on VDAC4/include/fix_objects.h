// SPDX-License-Identifier: MIT
#pragma once
#include "object_scene.h"
#include <cstring>
namespace mslug {
// Resident source descriptors for connected FIX glyphs. Texture indices and
// their one-pass ARGB8888 palette occupy the same aligned Evo DMA bank.
struct FixObjects {
    struct Part {uint32_t tex,pal;uint16_t x,y,w,h,colors,reserved;};
    struct Binding {uint32_t slot,colors[15];};
    struct Item {
        uint16_t x,y,w,h,bios,colors,parts,reserved;
        const uint16_t* cells()const{return reinterpret_cast<const uint16_t*>(this+1);}
        const Binding* bindings()const{return reinterpret_cast<const Binding*>(cells()+((w*h+1)&~1));}
        const Part* images()const{return reinterpret_cast<const Part*>(bindings()+colors);}
        unsigned bytes()const{return sizeof(Item)+((2*w*h+3)&~3u)+colors*sizeof(Binding)+parts*sizeof(Part);}
        bool matches(const ObjectScene& scene)const{
            if(bios!=scene.bios_font)return false;
            for(unsigned i=0;i<w;++i)if(std::memcmp(cells()+i*h,scene.fix+(x+i)*28+y,2*h))return false;
            for(unsigned i=0;i<colors;++i){
                const auto& b=bindings()[i];
                if(std::memcmp(b.colors,scene.colors+16*b.slot+1,sizeof b.colors))return false;
            }
            return true;
        }
    };
    static_assert(sizeof(Item)==16&&sizeof(Part)==20&&sizeof(Binding)==64);
    static constexpr unsigned max_items=32,max_visible_parts=32;
    const Item* items[max_items]{};
    unsigned count=0;
    uint32_t file=0;
    static bool valid_part(const Part& p,unsigned banks){
        return p.w&&p.h&&p.w<=511&&p.h<=511&&p.x+p.w<=640&&p.y+p.h<=480&&p.colors&&p.colors<=256&&
               !p.reserved&&p.tex/32768<banks&&p.tex/32768==p.pal/32768&&!(p.pal&3)&&
               unsigned(p.w)*p.h<=32768-(p.tex&32767)&&4u*p.colors<=32768-(p.pal&32767);
    }
    bool start(const uint8_t* data,unsigned bytes,uint32_t first,unsigned banks){
        if(!data||!bytes||!banks||(first&32767)||banks>65535)return false;
        unsigned slot=0,used=0;
        while(used<bytes){
            if(bytes-used<sizeof(Item)||slot==max_items)return false;
            const auto* item=reinterpret_cast<const Item*>(data+used);
            if(!item->w||!item->h||!item->x||item->x+item->w>39||item->y+item->h>28||item->bios>1||
               !item->colors||item->colors>16||!item->parts||item->parts>max_visible_parts||item->reserved||
               item->bytes()>bytes-used)return false;
            for(unsigned i=0;i<item->colors;++i)if(item->bindings()[i].slot>=16)return false;
            for(unsigned i=0;i<item->parts;++i)if(!valid_part(item->images()[i],banks))return false;
            items[slot++]=item;used+=item->bytes();
        }
        count=slot;file=first;return true;
    }
};
}
