// SPDX-License-Identifier: MIT
#include "object_scene.h"
#include "object_key.h"
#include <cstring>
namespace mslug {
bool ObjectSceneEncoder::capture(ObjectScene& out,const uint16_t* vram,const uint32_t* writers,
        const uint32_t* contexts,const uint32_t* colors,bool bios_font,uint8_t animation,const uint32_t* serials,
        ObjectSceneReuse* reuse,const uint32_t* versions){
    const bool initialized=reuse&&reuse->destination==&out;
    const unsigned old_count=initialized&&serials&&reuse->sources==serials?out.count:0;
    if(reuse)reuse->destination=nullptr; // a failed capture forces the next one to refresh
    hashes_=0;error_column_=381;out.count=0;out.bios_font=bios_font;out.animation=animation;
    if(initialized&&versions&&reuse->palette_bank==colors){
        for(unsigned group=0;group<64;){
            if(reuse->palette_versions[group]==versions[group]){++group;continue;}
            const unsigned first=group;
            do{reuse->palette_versions[group]=versions[group];++group;}
            while(group<64&&reuse->palette_versions[group]!=versions[group]);
            std::memcpy(out.colors+first*64,colors+first*64,(group-first)*64*sizeof(uint32_t));
        }
    }else{
        std::memcpy(out.colors,colors,sizeof out.colors);
        if(reuse&&versions)std::memcpy(reuse->palette_versions,versions,sizeof reuse->palette_versions);
    }
    for(unsigned x=0;x<40;++x)std::memcpy(out.fix+x*28,vram+0x7000+x*32+2,28*sizeof(uint16_t));
    unsigned x=0,y=0,rows=0,zx=0,zy=0,root=0;
    for(unsigned n=0;n<381;++n){unsigned ctl=vram[0x8200+n],zoom=vram[0x8000+n];
        if(ctl&64){x=(x+zx+1)&511;zx=zoom>>8&15;}
        else{x=vram[0x8400+n]>>7;y=(512-(ctl>>7))&511;rows=ctl&63;zy=zoom&255;zx=zoom>>8&15;root=n;}
        if(!rows)continue;
        if(!writers[n]){error_column_=n;return false;}
        unsigned kind=writers[n]>=0x51000&&writers[n]<0x52000?0:n>=301?2:1;
        unsigned source_rows=rows>32?32:rows;auto& c=cache_[n];
        if(!serials||!c.valid||c.serial!=serials[n]||c.rows!=source_rows||c.kind!=kind){
            uint8_t key[140];unsigned used=0;
            auto word=[&](unsigned value){key[used++]=uint8_t(value);key[used++]=uint8_t(value>>8);};
            auto dword=[&](unsigned value){word(value);word(value>>16);};
            dword(kind);dword(1);dword(source_rows);c.count=0;
            for(unsigned row=0;row<source_rows;++row){unsigned tile=vram[n*64+row*2],attr=vram[n*64+row*2+1],palette=attr>>8;
                unsigned slot=0;while(slot<c.count&&c.palettes[slot]!=palette)++slot;
                if(slot==c.count)c.palettes[c.count++]=uint8_t(palette);
                unsigned normalized=(attr&31)|(slot<<8);
                word(tile);word(normalized);
            }
            ObjectKey hash;hash.update(key,used);hash.finish(c.key);++hashes_;
            c.valid=true;c.rows=uint8_t(source_rows);c.kind=uint8_t(kind);c.serial=serials?serials[n]:0;
        }
        const unsigned index=out.count++;
        auto& s=out.sprites[index];
        if(index>=old_count||s.column!=n||s.source_revision!=c.serial||s.kind!=kind||
           (s.rows>32?32u:s.rows)!=source_rows){
            std::memcpy(s.key,c.key,sizeof s.key);
            s.source_revision=c.serial;
            // SCB1 already holds this immutable revision on the logic core.
            // Preserve all 32 shrink samples, including rows past source_rows.
            unsigned attributes=0;
            for(unsigned row=0;row<32;++row){
                const uint16_t* pair=vram+n*64+2*row;
                s.tiles[row]=pair[0]|(uint32_t(pair[1])<<16);
                attributes|=pair[1];
            }
            s.auto_animation=uint8_t(attributes&12);
            std::memcpy(s.palettes,c.palettes,c.count);s.palette_count=c.count;
        }
        s.x=int16_t(x>496?int(x)-512:int(x));s.y=uint16_t(y);s.column=uint16_t(n);s.root=uint16_t(root);
        s.rows=uint8_t(rows);s.zoom_x=uint8_t(zx);s.zoom_y=uint8_t(zy);s.kind=uint8_t(kind);s.context=contexts?contexts[n]:0;
    }
    if(reuse){reuse->destination=&out;reuse->sources=serials;reuse->palette_bank=versions?colors:nullptr;}
    return true;
}
}
