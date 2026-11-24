// SPDX-License-Identifier: MIT
// Palette-independent P8 forms. Source pairs retain the exact existing HQ
// color arithmetic; only a small immutable palette changes during a fade.
#include "ft_hq_video.h"
#include <cstring>
namespace mslug {
namespace {
unsigned bucket(const uint32_t* k){return (k[2]^k[3]^(k[4]>>9)^k[5])&255;}
void geometry_key(const uint32_t* token,uint32_t* key){key[0]=0x5049584c;key[1]=token[0];key[2]=token[1];key[3]=key[4]=key[5]=0;}
}
bool FtHqVideo::pair_shape(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height,uint32_t* key,unsigned& palette){
    if(!pair_enabled_||minimum_bright_pixels_)return false;
    palette=strip.row_palettes[top];if(palette>=plan.palette_count)return false;
    for(unsigned y=1;y<height;++y){unsigned p=strip.row_palettes[top+y];if(p>=plan.palette_count||palette_ids_[p]!=palette_ids_[palette])return false;}
    if(!sprite_key(plan,strip,top,height,key,false))return false;
    unsigned y=strip.y+top;key[0]|=(y%7)<<16;key[1]|=(hq_y(y+height)-hq_y(y))<<16;
    for(auto& negative:negative_keys_)if(!std::memcmp(negative,key,24))return false;
    return true;
}
FtHqVideo::PairMeta* FtHqVideo::pair_find(const uint32_t* key){
    for(uint16_t at=pair_heads_[bucket(key)];at!=65535;at=pair_meta_[at].next){auto& m=pair_meta_[at];
        if(!std::memcmp(m.key,key,24)){m.used=pair_epoch_;return &m;}}
    return nullptr;
}
FtHqVideo::PairMeta* FtHqVideo::pair_store(const uint32_t* key){
    unsigned slot=128;
    for(unsigned i=0;i<128;++i){auto& m=pair_meta_[i];
        if(m.key[0]&&!std::memcmp(m.key,key,24)){slot=i;break;}
        if(!m.key[0]){slot=i;break;}
        if(m.used!=pair_epoch_&&(slot==128||m.used<pair_meta_[slot].used))slot=i;
    }
    if(slot==128)return nullptr;
    auto& m=pair_meta_[slot];if(m.key[0]){uint16_t* link=&pair_heads_[bucket(m.key)];while(*link!=65535&&*link!=slot)link=&pair_meta_[*link].next;if(*link==slot)*link=m.next;}
    m=PairMeta{};std::memcpy(m.key,key,24);if(!++pair_token_[0])++pair_token_[1];
    m.token[0]=pair_token_[0];m.token[1]=pair_token_[1];m.used=pair_epoch_;m.count=uint16_t(colors_.count);
    for(unsigned i=0;i<m.count;++i)m.pairs[i]=uint16_t(colors_.rgba[i]);
    unsigned h=bucket(key);m.next=pair_heads_[h];pair_heads_[h]=uint16_t(slot);return &m;
}
void FtHqVideo::pair_candidate(const uint32_t* key,unsigned palette){
    // Static forms use the original combined resource. Promote only when the
    // same geometry is actually observed with changed colors, as in R-Type.
    unsigned saved=colors_.count;colors_.count=0;auto* m=pair_store(key);colors_.count=saved;
    if(m)m->token[0]=palette_ids_[palette];
}
bool FtHqVideo::pair_cached(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height){
    uint32_t key[6];unsigned palette;
    if(!pair_shape(plan,strip,top,height,key,palette))return false;
    auto* m=pair_find(key);if(!m||!m->count)return false;
    uint32_t g[6];geometry_key(m->token,g);FtTextureCache::Texture t;
    return textures_.find(g,sizeof g,t);
}
bool FtHqVideo::pair_draw(const MsVideoPlan& plan,PairMeta& meta,FtTextureCache::Texture t,unsigned palette,unsigned width,unsigned height,int x,int y){
    if(!t.pixel_bytes)return true;
    uint32_t pkey[6]={0x50414c45,meta.token[0],meta.token[1],palette_ids_[palette],palette_format_,0};FtTextureCache::Texture p;
    if(!textures_.find(pkey,sizeof pkey,p)){
        for(unsigned i=0;i<meta.count;++i)colors_.rgba[i]=color(plan,palette,meta.pairs[i]);
        unsigned bytes=pack_palette(meta.count,palette_format_);
        if(!textures_.store(pkey,sizeof pkey,bytes,0,0,p,0,palette_format_))return fail("HQ RAM_G CAPACITY");
        if(!io_.upload(io_.context,p.palette,colors_.rgba,bytes))return fail("PAIR PALETTE WRITE");
        cursor_+=bytes;io_.service(io_.context);
    }
    t.palette=p.palette;t.palette_bytes=p.palette_bytes;t.format=p.format;
    return draw(t,width,height,x,y);
}
bool FtHqVideo::pair_put(const MsVideoPlan& plan,const uint32_t* key,unsigned palette,unsigned width,unsigned height,unsigned stride,int x,int y){
    auto* meta=pair_store(key);if(!meta)return false;
    unsigned left=width,top=height,right=0,bottom=0,geometry=0,bytes=0;
    for(unsigned row=0;row<height;++row)for(unsigned col=0;col<width;++col)if(pixels_[row*stride+col]){
        if(col<left)left=col;
        if(row<top)top=row;
        if(col+1>right)right=col+1;
        if(row+1>bottom)bottom=row+1;
    }
    if(right){unsigned w=right-left,h=bottom-top,packed=(w+31)&~31u;
        for(unsigned row=0;row<h;++row)std::memmove(pixels_+row*w,pixels_+(top+row)*stride+left,w);
        for(unsigned row=h;row-->0;){std::memmove(pixels_+row*packed,pixels_+row*w,w);std::memset(pixels_+row*packed+w,0,packed-w);}
        bytes=packed*h;geometry=left|(top<<8)|(w<<16)|(h<<24);
    }
    uint32_t g[6];geometry_key(meta->token,g);FtTextureCache::Texture texture;
    if(!textures_.store(g,sizeof g,0,bytes,0,texture,geometry))return fail("HQ RAM_G CAPACITY");
    if(bytes){if(!io_.upload(io_.context,texture.source,pixels_,bytes))return fail("PAIR GEOMETRY WRITE");cursor_+=bytes;io_.service(io_.context);}
    return pair_draw(plan,*meta,texture,palette,width,height,x,y);
}
}
