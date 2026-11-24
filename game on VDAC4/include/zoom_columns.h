// SPDX-License-Identifier: MIT
#pragma once
#include "object_key.h"
#include "object_scene.h"

namespace mslug {
inline unsigned zoom_column_sample(unsigned subline,unsigned rows,unsigned zoom_y,const uint8_t* zoom){
    unsigned line=subline&255;
    bool reflect=(subline&256)!=0;
    if(reflect)line^=255;
    if(rows>32){
        const unsigned period=2*(zoom_y+1);
        line%=period;
        if(line>zoom_y){line=period-1-line;reflect=!reflect;}
    }
    const unsigned sample=zoom[zoom_y*256+line];
    return reflect?sample^511:sample;
}

struct ZoomColumnRecipe {
    uint32_t key[4]{};
    uint8_t palettes[16]{};
    unsigned count=0;
};

class ZoomColumnKeys {
public:
    bool make(const ObjectSprite& sprite,unsigned phase,const uint8_t* zoom,ZoomColumnRecipe& out){
        if(!zoom||!sprite.rows||sprite.rows>63||sprite.zoom_x>15||sprite.column>=381)return false;
        if(zoom_!=zoom){
            zoom_=zoom;
            for(auto& shape:shapes_)shape.tag=0;
            for(auto& recipe:recipes_)recipe.revision=0;
        }
        const unsigned pose=sprite.column|(unsigned(sprite.rows)<<9)|(unsigned(sprite.zoom_x)<<15)|
            (unsigned(sprite.zoom_y)<<19);
        auto& cached=recipes_[sprite.column&63];
        if(sprite.source_revision&&cached.revision==sprite.source_revision&&
           cached.pose==(pose|((phase&cached.phase_mask)<<27))){
            out=cached.recipe;
            return out.count!=0;
        }
        unsigned phase_mask=0;
        const bool ready=encode(sprite,phase,mask(sprite,zoom),out,phase_mask);
        if(sprite.source_revision){
            // Static tiles keep the same recipe across all animation ticks.
            // Four- and eight-phase native tile attributes select the bits.
            if(!ready)phase_mask=0;
            cached={sprite.source_revision,pose|((phase&phase_mask)<<27),phase_mask,out};
        }
        return ready;
    }

private:
    struct Shape {unsigned tag=0;uint32_t slots=0;};
    struct Cached {uint32_t revision=0,pose=0,phase_mask=0;ZoomColumnRecipe recipe;};
    Shape shapes_[32]{};
    Cached recipes_[64]{};
    const uint8_t* zoom_=nullptr;

    uint32_t mask(const ObjectSprite& sprite,const uint8_t* zoom){
        const unsigned tag=(unsigned(sprite.rows)<<8)|sprite.zoom_y;
        auto& shape=shapes_[(sprite.rows*19+sprite.zoom_y)&31];
        if(shape.tag!=tag){
            const unsigned height=(sprite.rows<=32?sprite.rows:32)*16;
            uint32_t slots=0;
            for(unsigned line=0;line<height;++line)
                slots|=1u<<(zoom_column_sample(line,sprite.rows,sprite.zoom_y,zoom)>>4);
            shape={tag,slots};
        }
        return shape.slots;
    }

    static bool encode(const ObjectSprite& s,unsigned phase,uint32_t slots,ZoomColumnRecipe& out,unsigned& phase_mask){
        uint8_t key[16+32*4]={'Z','C','O','L','P','8','V','1',s.rows,s.zoom_x,s.zoom_y};
        unsigned at=12;
        auto word=[&](uint32_t value){for(unsigned n=0;n<4;++n)key[at++]=uint8_t(value>>(8*n));};
        word(slots);
        out.count=0;
        for(unsigned n=0;n<32;++n){
            if(!(slots&(1u<<n)))continue;
            const unsigned tile=s.tiles[n],attr=tile>>16;
            unsigned code=((tile&65535)|((attr<<12)&0xf0000))&0x1ffff;
            if(attr&8){phase_mask=7;code=(code&~7u)|(phase&7);}
            else if(attr&4){phase_mask|=3;code=(code&~3u)|(phase&3);}
            const unsigned palette=attr>>8;
            unsigned slot=0;
            while(slot<out.count&&out.palettes[slot]!=palette)++slot;
            if(slot==out.count){
                if(out.count==16){out.count=0;return false;}
                out.palettes[out.count++]=uint8_t(palette);
            }
            word(code|((attr&3)<<17)|(slot<<19));
        }
        key[11]=uint8_t(out.count);
        ObjectKey digest;digest.update(key,at);digest.finish(out.key);
        return out.count!=0;
    }
};
}
