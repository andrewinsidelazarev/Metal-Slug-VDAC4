// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>
#include "actor_poses.h"
namespace mslug {
// Mirrors tools/pack_hq_canvas.py. One P8 image per cell, with ARGB8888
// palettes for disjoint row ranges. Bit 0 marks a stored cell, bit 2 opacity.
struct ObjectHq {
    static constexpr unsigned bank=32768, sprites=131072, glyphs=4096;
    static constexpr unsigned info_bytes=(sprites+2*glyphs)/2;
    static constexpr unsigned info_extent=(info_bytes+bank-1)/bank*bank;
    static constexpr unsigned sprite_banks=(sprites+28)/29, font_banks=(glyphs+112)/113;
    static constexpr unsigned texture_bytes=(sprite_banks+2*font_banks)*bank;
    uint32_t first=0;
    const uint8_t* info=nullptr;
    struct Column {uint32_t key[4],first,count;};
    // Two nibbles count fully transparent native columns on the left and right.
    // Older DATs leave the byte zero.
    struct Strip {uint32_t offset;uint16_t top,lines;uint8_t width,palette,flags,edges;uint32_t material;};
    static_assert(sizeof(Column)==24 && sizeof(Strip)==16);
    const Column* columns=nullptr;
    const Strip* strips=nullptr;
    unsigned column_count=0;
    uint32_t strip_at=0;
    const uint32_t* cell_books=nullptr;
    static constexpr unsigned cells_per_page=4096;
    const uint8_t* const* book_pages=nullptr;
    bool compact_books=false;
    struct Variant {
        uint32_t book,palette,offset;
        // A single-band cell can use the whole height without fetching its
        // cold row dictionary. The count encodes 1..256 P8 palette entries.
        unsigned single_count()const{return offset>>31?1+((offset>>23)&255):0;}
        uint32_t address()const{return offset>>31?offset&0x7fffff:offset;}
    };
    const uint32_t* colors=nullptr;
    const Variant* variants=nullptr;
    unsigned color_count=0,variant_count=0;
    uint32_t palette_at=0,palette_bytes=0;
    unsigned palette_page=bank;
    int color_id(const uint32_t* native)const {
        unsigned lo=0,hi=color_count;
        while(lo<hi){
            unsigned m=lo+(hi-lo)/2;const auto* p=colors+m*16;
            int order=0;
            for(unsigned i=1;i<16&&!order;++i)order=(p[i]>native[i])-(p[i]<native[i]);
            if(!order)return int(m);
            if(order<0)lo=m+1;else hi=m;
        }
        return -1;
    }
    const Variant* variant(uint32_t token,int id)const {
        if(id<0)return nullptr;
        unsigned lo=0,hi=variant_count;
        while(lo<hi){
            unsigned m=lo+(hi-lo)/2;const auto& v=variants[m];
            if(v.book==token&&v.palette==unsigned(id))return &v;
            if(v.book<token||(v.book==token&&v.palette<unsigned(id)))lo=m+1;else hi=m;
        }
        return nullptr;
    }
    const uint8_t* hot=nullptr;
    uint32_t cold_at=0,hot_bytes=0,cold_bytes=0;
    static constexpr unsigned cells=sprites+2*glyphs;
    uint32_t material(unsigned set,unsigned id)const{
        const unsigned cell=set?sprites+(set-1)*glyphs+id:id;
        if(!book_pages)return cell_books[cell];
        const uint8_t* page=book_pages[cell/cells_per_page];
        const unsigned slot=cell%cells_per_page;
        if(!compact_books)return reinterpret_cast<const uint32_t*>(page)[slot];
        const uint8_t* p=page+3*slot;
        const unsigned half=p[0]|(unsigned(p[1])<<8)|(unsigned(p[2])<<16);
        const unsigned split=(cold_bytes+1)/2;
        return half<split?2*half:0x80000000u|((half-split)*2);
    }
    const Column* find(const uint32_t* key)const {
        unsigned lo=0,hi=column_count;
        while(lo<hi){
            unsigned mid=lo+(hi-lo)/2;
            const auto& c=columns[mid];
            int order=0;
            for(unsigned i=0;i<4&&!order;++i)order=(c.key[i]>key[i])-(c.key[i]<key[i]);
            if(!order)return &c;
            if(order<0)lo=mid+1;else hi=mid;
        }
        return nullptr;
    }
    unsigned flags(unsigned set,unsigned id)const {
        unsigned n=set?sprites+(set-1)*glyphs+id:id;
        return (info[n/2]>>((n%2)*4))&15;
    }
    uint32_t file(unsigned set,unsigned id)const {
        return first+(set?sprite_banks+(set-1)*font_banks+id/113:id/29)*bank;
    }
    static unsigned offset(unsigned set,unsigned id){return set?(id%113)*288:(id%29)*1120;}
    struct SpritePage {uint32_t bits[8];uint16_t first[8];};
    static_assert(sizeof(SpritePage)==48);
    struct SpriteAtlas {
        const uint16_t* directory=nullptr;
        const SpritePage* pages=nullptr;
        const uint16_t* slots=nullptr;
        uint32_t first=0;
    } atlas{};
    static unsigned sprite_index_bytes(unsigned pages,unsigned cells){
        return 1024+pages*sizeof(SpritePage)+cells*2;
    }
    static unsigned bit_count(uint32_t v){
        // The target ELF ABI does not export the compiler's popcount helper.
        v-=(v>>1)&0x55555555u;
        v=(v&0x33333333u)+((v>>2)&0x33333333u);
        return (((v+(v>>4))&0x0f0f0f0fu)*0x01010101u)>>24;
    }
    bool attach_sprite_atlas(const void* data,unsigned page_count,unsigned count,unsigned banks,uint32_t at){
        if(!data||!page_count||page_count>512||!count||count>65535||!banks||banks>65535/29||
           count>banks*29||(at%bank))return false;
        SpriteAtlas index;
        index.directory=static_cast<const uint16_t*>(data);
        index.pages=reinterpret_cast<const SpritePage*>(index.directory+512);
        index.slots=reinterpret_cast<const uint16_t*>(index.pages+page_count);
        index.first=at;
        unsigned page=0,seen=0;
        for(unsigned n=0;n<512;++n){
            if(!index.directory[n])continue;
            if(page>=page_count||index.directory[n]!=page+1)return false;
            const auto& row=index.pages[page++];
            for(unsigned part=0;part<8;++part){
                if(row.first[part]!=seen)return false;
                seen+=bit_count(row.bits[part]);
            }
        }
        if(page!=page_count||seen!=count)return false;
        for(unsigned i=0;i<count;++i)if(index.slots[i]>=banks*29)return false;
        atlas=index;
        return true;
    }
    uint32_t sprite_address(unsigned id)const{
        if(atlas.directory){
            const unsigned p=atlas.directory[id>>8];
            if(p){
                const auto& group=atlas.pages[p-1];
                const unsigned part=(id>>5)&7;
                const uint32_t mask=group.bits[part],bit=1u<<(id&31);
                if(mask&bit){
                    const unsigned slot=atlas.slots[group.first[part]+bit_count(mask&(bit-1))];
                    return atlas.first+slot/29*bank+slot%29*1120;
                }
            }
        }
        return file(0,id)+offset(0,id);
    }
    FixObjects fix_objects{};
    ActorPoses actor_poses{};
};
}
