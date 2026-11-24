// SPDX-License-Identifier: MIT
#include "ft_video.h"
#include <cstring>
namespace mslug {
void FtVideo::Colors::reset() { count=1;rgba[0]=0;std::memset(slots,255,sizeof slots); }
bool FtVideo::Colors::index(uint32_t color,uint8_t& out) {
    if(!color) {out=0;return true;}
    unsigned at=(color*2654435761u)>>23;
    while(slots[at]!=65535) {
        if(keys[at]==color) {out=uint8_t(slots[at]);return true;}
        at=(at+1)&511;
    }
    if(count==256) return false;
    keys[at]=color;slots[at]=uint16_t(count);rgba[count]=color;out=uint8_t(count++);return true;
}
bool FtVideo::start(VideoIo io,VideoAssets assets,uint32_t c4,uint32_t cart,uint32_t bios) {
    if(!io.upload||!io.wait_swap||!io.present||!io.pump||!io.service||!io.alive||
       !assets.begin||!assets.request||!assets.status||!assets.view||!assets.release) return false;
    io_=io;assets_=assets;c4_=c4;fix_cart_=cart;fix_bios_=bios;bank_=0;error_="";
    textures_.reset();std::memset(palette_heads_,255,sizeof palette_heads_);
    std::memset(backdrop_valid_,0,sizeof backdrop_valid_);
    for(auto& p:palette_keys_)p=PaletteKey{};
    palette_clock_=palette_serial_=0;return true;
}
uint32_t FtVideo::palette_key(const uint32_t* colors) {
    uint32_t h=2166136261u;for(unsigned i=0;i<16;++i)h=(h^colors[i])*16777619u;
    for(uint16_t i=palette_heads_[h&511];i!=65535;i=palette_keys_[i].next) {
        auto& p=palette_keys_[i];if(p.hash==h&&!std::memcmp(p.colors,colors,64)){p.age=++palette_clock_;return p.id;}
    }
    unsigned at=0;
    for(unsigned i=0;i<256;++i){if(!palette_keys_[i].id){at=i;break;}if(palette_keys_[i].age<palette_keys_[at].age)at=i;}
    auto& p=palette_keys_[at];
    if(p.id) {
        uint16_t* link=&palette_heads_[p.hash&511];while(*link!=65535&&*link!=at)link=&palette_keys_[*link].next;
        if(*link==at)*link=p.next;
    }
    std::memcpy(p.colors,colors,64);p.hash=h;p.age=++palette_clock_;p.id=++palette_serial_;
    p.next=palette_heads_[h&511];palette_heads_[h&511]=uint16_t(at);return p.id;
}
namespace {
// 128-bit content fingerprints include every raster row and only palettes
// actually referenced by that form. This bounds metadata while retaining
// complete sprite/panel/font forms, including mid-character raster updates.
void shape_begin(uint32_t* key,uint32_t kind,uint32_t geometry){
    key[0]=kind;key[1]=geometry;key[2]=2166136261u;key[3]=0x9e3779b9u;key[4]=0x85ebca6bu;key[5]=0xc2b2ae35u;
}
void shape_word(uint32_t* key,uint32_t w){
    key[2]=(key[2]^w)*16777619u;key[3]=(key[3]+w)*0x9e3779b1u;
    key[4]^=w+0x9e3779b9u+(key[4]<<6)+(key[4]>>2);key[5]=(key[5]^((w<<13)|(w>>19)))*0x85ebca6bu;
}
}
unsigned FtVideo::sprite_key(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height,uint32_t* key,bool colors){
    shape_begin(key,colors?1:0x101,strip.width|(height<<8));
    for(unsigned y=0;y<height;++y){unsigned p=strip.row_palettes[top+y];if(p>=plan.palette_count)return 0;
        shape_word(key,strip.rows[top+y]);if(colors)shape_word(key,palette_ids_[p]);}
    return 24;
}
unsigned FtVideo::fix_key(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned height,uint32_t* key,unsigned width){
    shape_begin(key,2,height|(width<<8));
    for(unsigned y=0;y<height;++y){const auto& row=plan.fix[top+y];shape_word(key,row.bios);
        for(unsigned col=x/8;col<(x+width)/8;++col){unsigned code=row.cells[col],p=row.palettes[code>>12];if(p>=plan.palette_count)return 0;
            shape_word(key,code);shape_word(key,palette_ids_[p]);}}
    return 24;
}
bool FtVideo::draw_texture(const FtTextureCache::Texture& t,unsigned width,unsigned height,int x,int y) {
    if(!t.pixel_bytes)return true;
    bright_pixels_+=t.bright;
    emit(0x01000000|t.source);emit(0x2a000000|t.palette);
    emit(0x08000000|((width*3)<<9)|(height*3));vertex(32+x*3,48+y*3);
    return ok_;
}
bool FtVideo::cached(const void* key,unsigned bytes,unsigned width,unsigned height,int x,int y) {
    FtTextureCache::Texture texture;
    if(!ensure_texture(key,bytes,texture))return false;
    ++cache_hits_;draw_texture(texture,width,height,x,y);return true;
}
bool FtVideo::ensure_texture(const void* key,unsigned bytes,FtTextureCache::Texture& texture) {
    if(textures_.find(key,bytes,texture))return true;
    FtTextureCache::Texture source;
    if(!io_.copy||!textures_.find_elsewhere(key,bytes,source))return false;
    if(!textures_.store(key,bytes,source.palette_bytes,source.pixel_bytes,source.bright,texture,source.geometry,source.format)){fail("RAM_G ATLAS COPY CAPACITY");return false;}
    unsigned count=source.palette_bytes+source.pixel_bytes;
    if(count&&!io_.copy(io_.context,texture.palette,source.palette,count)){fail("SLOT1 MEMCPY");return false;}
    copy_bytes_+=count;return true;
}
bool FtVideo::save_bitmap(const void* key,unsigned bytes,unsigned width,unsigned height,unsigned stride,int x,int y) {
    unsigned pixels=colors_.count==1?0:stride*height,palette=pixels?colors_.count*4:0,bright=0;
    if(minimum_bright_pixels_)for(unsigned row=0;row<height&&bright<256;++row)for(unsigned col=0;col<width&&bright<256;++col) {
        uint32_t c=colors_.rgba[indices_[row*stride+col]];
        if(((c>>16)&255)>=64||((c>>8)&255)>=64||(c&255)>=64)++bright;
    }
    FtTextureCache::Texture texture;
    if(!textures_.store(key,bytes,palette,pixels,bright,texture))return fail("RAM_G ATLAS CAPACITY");
    if(pixels) {
        if(!io_.upload(io_.context,texture.palette,colors_.rgba,palette)||!io_.upload(io_.context,texture.source,indices_,pixels))return fail("FT812 ATLAS WRITE");
        cursor_+=palette+pixels;io_.service(io_.context);
    }
    return draw_texture(texture,width,height,x,y);
}
bool FtVideo::fail(const char* error) {if(ok_) error_=error;ok_=false;return false;}
void FtVideo::emit(uint32_t word) {
    if(compact_dl_){
        unsigned op=word>>24;
        // Только идемпотентные установки состояния. Порядок примитивов,
        // BEGIN/END, CLEAR и DISPLAY сохраняется.
        if(op==29||op==30||op==34||op==35||op==36)dl_state_valid_=0;
        bool state=(op>=1&&op<=28)||op==32||(op>=40&&op<=44);
        if(state){uint64_t bit=uint64_t(1)<<op;
            if((dl_state_valid_&bit)&&dl_state_[op]==word)return;
            if(op==5)dl_state_valid_&=~((uint64_t(1)<<1)|(uint64_t(1)<<7)|(uint64_t(1)<<8)|(uint64_t(1)<<40)|(uint64_t(1)<<41));
            dl_state_[op]=word;dl_state_valid_|=bit;
        }
    }
    if(words_>=2048) {fail("FT812 DISPLAY LIST CAPACITY");return;}
    dl_[words_++]=word;
}
void FtVideo::vertex(int x,int y) {
    emit(0x40000000u|((uint32_t(x*16)&32767)<<15)|(uint32_t(y*16)&32767));
}
void FtVideo::layout(unsigned stride) {
    emit(0x07000000u|(16u<<19)|(stride<<9)|64);emit(0x28000000);emit(0x29000000);
}
void FtVideo::matrix(unsigned a,unsigned c,unsigned e,unsigned f) {
    emit(0x15000000|a);emit(0x16000000);emit(0x17000000|c);
    emit(0x18000000);emit(0x19000000|e);emit(0x1a000000|f);
}
uint32_t FtVideo::upload(const void* bytes,unsigned length) {
    unsigned padded=(length+3)&~3u;
    if(!ok_ || padded>0x100000 || cursor_>0x100000-padded) {fail("RAM_G FRAME CAPACITY");return UINT32_MAX;}
    if(length!=padded) {fail("UNALIGNED GPU PAYLOAD");return UINT32_MAX;}
    uint32_t address=write_bank_*0x100000+cursor_;cursor_+=padded;
    if(!io_.upload(io_.context,address,bytes,length)) {fail("FT812 TEXTURE WRITE");return UINT32_MAX;}
    io_.service(io_.context);return address;
}
bool FtVideo::block(AssetFrame frame,uint32_t address) {
    auto status=assets_.request(assets_.context,frame,address/AsyncAssets::block_bytes);
    return status==AssetStatus::ready||status==AssetStatus::pending||fail("ASSET PREFETCH CAPACITY/READ");
}
const uint8_t* FtVideo::data(AssetFrame frame,uint32_t address) {
    const uint8_t* pointer=assets_.view(assets_.context,frame,address/AsyncAssets::block_bytes);
    if(!pointer) {fail("ASSET NOT READY");return nullptr;}
    return pointer+address%AsyncAssets::block_bytes;
}
bool FtVideo::wait(AssetFrame frame) {
    if(!frame.serial)return true; // Its complete retained texture is pinned for this DL.
    while(ok_&&io_.alive(io_.context)) {
        auto status=assets_.status(assets_.context,frame);
        if(status==AssetStatus::ready) return true;
        if(status!=AssetStatus::pending) return fail("ASSET READ FAILED");
        io_.pump(io_.context);
    }
    return fail("VIDEO CANCELLED");
}
void FtVideo::release(AssetFrame& frame) {
    if(frame.serial) assets_.release(assets_.context,frame);
    frame.serial=0;
}
bool FtVideo::request_strip(AssetFrame& frame,const MsSpriteStrip& strip) {
    uint32_t key[50];FtTextureCache::Texture texture;
    unsigned bytes=sprite_key(*plan_,strip,0,strip.height,key);
    if(ensure_texture(key,bytes,texture)){frame={};return true;}
    frame=assets_.begin(assets_.context);
    if(!frame.serial) return fail("ASSET FRAME TICKETS");
    for(unsigned y=0;y<strip.height;++y) {
        uint32_t row=strip.rows[y];
        if(!block(frame,c4_+(row&0x1ffff)*128+((row>>17)&15)*8)) return false;
    }
    return true;
}
bool FtVideo::bitmap(unsigned width,unsigned height,int x,int y) {
    if(colors_.count==1) return true; // Entirely transparent: no GPU upload/draw.
    uint32_t palette=upload(colors_.rgba,colors_.count*4);
    unsigned stride=width>16?64:16;
    if(minimum_bright_pixels_&&bright_pixels_<minimum_bright_pixels_) {
        for(unsigned row=0;row<height&&bright_pixels_<minimum_bright_pixels_;++row)
            for(unsigned col=0;col<width&&bright_pixels_<minimum_bright_pixels_;++col) {
                if(x+int(col)<0||x+int(col)>=320||y+int(row)<0||y+int(row)>=224)continue;
                uint32_t color=colors_.rgba[indices_[row*stride+col]];
                if(((color>>16)&255)>=64||((color>>8)&255)>=64||(color&255)>=64)++bright_pixels_;
            }
    }
    uint32_t source=upload(indices_,stride*height);
    if(!ok_) return false;
    emit(0x01000000|source);emit(0x2a000000|palette);
    emit(0x08000000|((width*3)<<9)|(height*3));vertex(32+x*3,48+y*3);
    return ok_;
}
bool FtVideo::sprite(const MsVideoPlan& plan,const MsSpriteStrip& strip,AssetFrame frame,unsigned top,unsigned height) {
    uint32_t key[50];unsigned key_bytes=sprite_key(plan,strip,top,height,key);
    if(cached(key,key_bytes,strip.width,height,strip.x,strip.y+top))return ok_;
    colors_.reset();bool overflow=false;std::memset(indices_,0,height*16);
    for(unsigned y=0;y<height&&!overflow;++y) {
        uint32_t row=strip.rows[top+y];unsigned palette=strip.row_palettes[top+y];
        if(palette>=plan.palette_count) return fail("SPRITE PALETTE INDEX");
        uint32_t address=c4_+(row&0x1ffff)*128+((row>>17)&15)*8;
        const uint8_t* packed=data(frame,address);if(!packed) return false;
        unsigned mask=ms_zoom_mask(strip.width),out=0;
        for(unsigned x=0;x<16;++x) if(mask&(1u<<x)) {
            unsigned sx=(row&(1u<<21))?15-x:x;
            unsigned pen=(packed[sx/2]>>((sx&1)*4))&15;
            if(!colors_.index(plan.palettes[palette][pen],indices_[y*16+out++])) {overflow=true;break;}
        }
        io_.service(io_.context);
    }
    if(overflow) {
        if(height==1) return fail("SPRITE COLOR CAPACITY");
        unsigned half=height/2;
        return sprite(plan,strip,frame,top,half)&&sprite(plan,strip,frame,top+half,height-half);
    }
    return save_bitmap(key,key_bytes,strip.width,height,16,strip.x,strip.y+top);
}
bool FtVideo::fix(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height) {
    uint32_t key[50];unsigned key_bytes=fix_key(plan,x,top,height,key,width);
    if(cached(key,key_bytes,width,height,x,top))return ok_;
    colors_.reset();std::memset(indices_,0,height*64);bool overflow=false;
    for(unsigned batch=0;batch<height&&!overflow;batch+=8) {
        unsigned count=height-batch;if(count>8) count=8;
        AssetFrame frame=assets_.begin(assets_.context);
        if(!frame.serial) return fail("FIX ASSET TICKETS");
        for(unsigned y=0;y<count&&ok_;++y) {
            const auto& row=plan.fix[top+batch+y];uint32_t source=row.bios?fix_bios_:fix_cart_;
            for(unsigned col=0;col<width;col+=8) {
                unsigned cell=row.cells[(x+col)/8];
                if(!block(frame,source+(cell&4095)*64+((top+batch+y+16)&7)*8)) break;
            }
        }
        if(!ok_||!wait(frame)) {release(frame);return false;}
        for(unsigned y=0;y<count&&!overflow;++y) {
            const auto& row=plan.fix[top+batch+y];uint32_t source=row.bios?fix_bios_:fix_cart_;
            for(unsigned col=0;col<width&&!overflow;col+=8) {
                unsigned cell=row.cells[(x+col)/8],palette=row.palettes[cell>>12];
                if(palette>=plan.palette_count) {release(frame);return fail("FIX PALETTE INDEX");}
                const uint8_t* pixels=data(frame,source+(cell&4095)*64+((top+batch+y+16)&7)*8);
                if(!pixels) {release(frame);return false;}
                for(unsigned i=0;i<8&&col+i<width;++i) {
                    if(pixels[i]>15) {release(frame);return fail("FIX PIXEL DATA");}
                    if(!colors_.index(plan.palettes[palette][pixels[i]],indices_[(batch+y)*64+col+i])) {overflow=true;break;}
                }
            }
            io_.service(io_.context);
        }
        release(frame);
    }
    if(overflow) {
        if(height==1) return fail("FIX COLOR CAPACITY");
        unsigned half=height/2;
        return fix(plan,x,top,width,half)&&fix(plan,x,top+half,width,height-half);
    }
    // FIX always has a 64-byte texture stride, including any smaller last part.
    return save_bitmap(key,key_bytes,width,height,64,x,top);
}
bool FtVideo::backdrop(const MsVideoPlan& plan) {
    uint32_t palette=write_bank_*0x100000,source=palette+1024;
    if(!backdrop_valid_[write_bank_]||std::memcmp(backdrop_old_[write_bank_],plan.backdrop,sizeof plan.backdrop)) {
        colors_.reset();
        for(unsigned y=0;y<224;++y)if(!colors_.index(plan.backdrop[y],background_rows_[y]))return fail("BACKDROP COLORS");
        std::memset(indices_,0,224*4);for(unsigned y=0;y<224;++y)indices_[y*4]=background_rows_[y];
        if(!io_.upload(io_.context,palette,colors_.rgba,colors_.count*4)||!io_.upload(io_.context,source,indices_,224*4))return fail("BACKDROP WRITE");
        cursor_+=colors_.count*4+224*4;
        std::memcpy(backdrop_old_[write_bank_],plan.backdrop,sizeof plan.backdrop);backdrop_valid_[write_bank_]=true;
    }else ++cache_hits_;
    layout(4);matrix(0,0,85,64);emit(0x29000004);
    for(unsigned top=0;top<224;top+=64) {
        unsigned height=224-top;if(height>64) height=64;
        emit(0x01000000|(source+top*4));emit(0x2a000000|palette);
        emit(0x08000000|((960u&511)<<9)|(height*3));vertex(32,48+top*3);
    }
    return ok_;
}
bool FtVideo::frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels) {
    ok_=true;error_="";words_=cursor_=0;
    presented_=false;minimum_bright_pixels_=minimum_bright_pixels;bright_pixels_=0;
    if(plan.failed||plan.strip_count>MS_PLAN_STRIPS||plan.palette_count>MS_PLAN_PALETTES) return fail("INVALID VIDEO SNAPSHOT");
    if(!io_.wait_swap(io_.context)) return fail("FT812 SWAP WAIT");
    write_bank_=(bank_+1)%3;
    textures_.begin(write_bank_,4096);plan_=&plan;cache_hits_=copy_bytes_=0;
    for(unsigned p=0;p<plan.palette_count;++p)palette_ids_[p]=palette_key(plan.palettes[p]);
    unsigned count=0;
    for(unsigned sprite=0;sprite<381;++sprite) {
        unsigned guard=0;
        for(uint16_t at=plan.first[sprite];at!=MS_PLAN_NONE;at=plan.strips[at].next) {
            if(at>=plan.strip_count||count>=plan.strip_count||++guard>plan.strip_count) return fail("SPRITE CHAIN");
            order_[count++]=at;
        }
    }
    if(count!=plan.strip_count) return fail("INCOMPLETE SPRITE PLAN");
    AssetFrame tickets[2]{};
    if(count && !request_strip(tickets[0],plan.strips[order_[0]])) {release(tickets[0]);return false;}
    if(count>1 && !request_strip(tickets[1],plan.strips[order_[1]])) {release(tickets[0]);release(tickets[1]);return false;}
    emit(0x02000000);emit(0x1b000000);emit(0x1c400300);emit(0x26000007);
    emit(0x04ffffff);emit(0x100000ff);emit(0x2000000f);emit(0x09000700);emit(0x0b000014);
    emit(0x05000000);emit(0x1b000000|(32u<<11)|48u);emit(0x1c000000|(960u<<12)|672u);emit(0x1f000001);
    if(!backdrop(plan)) {release(tickets[0]);release(tickets[1]);return false;}
    layout(16);matrix(85,64,85,64);
    for(unsigned i=0;i<count&&ok_;++i) {
        unsigned slot=i&1;
        if(!wait(tickets[slot])||!sprite(plan,plan.strips[order_[i]],tickets[slot],0,plan.strips[order_[i]].height)) break;
        release(tickets[slot]);
        if(i+2<count&&!request_strip(tickets[slot],plan.strips[order_[i+2]])) break;
        if(io_.progress) io_.progress(io_.context,i+1,count+20);
    }
    release(tickets[0]);release(tickets[1]);
    if(!ok_) return false;
    layout(64);matrix(85,64,85,64);
    unsigned done=count;
    for(unsigned top=0;top<224&&ok_;top+=64) for(unsigned x=0;x<320&&ok_;x+=64) {
        unsigned height=224-top;if(height>64) height=64;
        if(!fix(plan,x,top,64,height)) return false;
        if(io_.progress) io_.progress(io_.context,++done,count+20);
    }
    emit(0x21000000);emit(0);
    if(!ok_) return false;
    if(io_.fence&&!io_.fence(io_.context))return fail("SLOT1 COMMAND FENCE");
    // Preparing a blank ROM transition must not replace the visible loader or
    // advance the protected RAM_G bank. Subsequent gameplay permits black/fades.
    if(bright_pixels_<minimum_bright_pixels_) return true;
    if(!io_.present(io_.context,dl_,words_)) return fail("FT812 PRESENT");
    bank_=write_bank_;presented_=true;
    return true;
}
}
