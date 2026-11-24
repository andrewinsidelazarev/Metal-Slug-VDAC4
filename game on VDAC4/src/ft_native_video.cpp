// SPDX-License-Identifier: MIT
#include "ft_native_video.h"
#include <cstring>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#ifndef NG_TARGET
#include <cstdio>
#include <cstdlib>
#include <array>
#include <set>
#endif
namespace mslug {
namespace {
void key_begin(uint32_t* key,uint32_t kind,uint32_t geometry){
    key[0]=kind;key[1]=geometry;key[2]=2166136261u;key[3]=0x9e3779b9u;key[4]=0x85ebca6bu;key[5]=0xc2b2ae35u;
}
// Две независимые 32-битные дорожки; key_end раскладывает их в 4 слова ключа.
void key_word(uint32_t* key,uint32_t w){
    key[2]=(key[2]^w)*16777619u;key[3]=((key[3]+w)*0x9e3779b1u);key[3]^=key[3]>>16;
}
void key_end(uint32_t* key){
    key[4]=(key[2]^0x85ebca6bu)*0xc2b2ae35u^key[3];key[5]=(key[3]^0x27d4eb2fu)*0x165667b1u^key[2];
}
bool bright_color(uint32_t c){return ((c>>16)&255)>=64||((c>>8)&255)>=64||(c&255)>=64;}
}
bool FtNativeVideo::start(VideoIo io,VideoAssets assets,uint32_t c4,uint32_t fix_cart,uint32_t fix_bios){
    if(!FtVideo::start(io,assets,c4,fix_cart,fix_bios))return false;
    textures_.shared(true);compact_dl_=true;
    palette_reset();std::memset(shadow_valid_,0,sizeof shadow_valid_);palette_frame_=0;
    return true;
}
bool FtNativeVideo::acquire_texture(const uint32_t* key,Part& part){
    part.program=uint16_t(current_program_);
    part.missing=!textures_.find(key,24,part.texture);part.catalog_offset=0;
    if(!part.missing)return true;
    const auto* r=catalog_.find(key);if(!r)return true;
    if(!textures_.store(key,24,0,r->bytes,r->used,part.texture,r->geometry,r->format,r->band))return fail("NATIVE RAM_G CAPACITY");
    part.catalog_offset=catalog_.base()+r->offset;
    part.missing=r->bytes?2:0;return true;
}
unsigned FtNativeVideo::sprite_slots(const MsSpriteStrip& strip,unsigned top,unsigned height,uint16_t* list,uint8_t* row_slot) const{
    unsigned count=0;
    for(unsigned y=0;y<height;++y){uint16_t p=strip.row_palettes[top+y];
        if(y&&p==strip.row_palettes[top+y-1]){row_slot[y]=row_slot[y-1];continue;}
        unsigned s=0;while(s<count&&list[s]!=p)++s;
        if(s==count){if(count==16)return 0;list[count++]=p;}
        row_slot[y]=uint8_t(s);
    }
    return count;
}
void FtNativeVideo::sprite_key_native(const MsSpriteStrip& strip,unsigned top,unsigned height,const uint8_t* row_slot,uint32_t* key) const{
    key_begin(key,3,strip.width|(height<<8));
    for(unsigned y=0;y<height;++y)key_word(key,strip.rows[top+y]|(uint32_t(row_slot[y])<<24));
    key_end(key);
}
void FtNativeVideo::fix_key_native(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height,uint32_t* key) const{
    key_begin(key,5,height|(width<<8)|(((top+16)&7)<<16));
    for(unsigned y=0;y<height;++y){const auto& row=plan.fix[top+y];key_word(key,row.bios);
        // Строки одной клетки отличаются только номером строки глифа.
        if(y&&((top+y+16)&7)&&!std::memcmp(row.cells+x/8,plan.fix[top+y-1].cells+x/8,width/8*2)&&row.bios==plan.fix[top+y-1].bios){key_word(key,0x80000000u);continue;}
        for(unsigned col=x/8;col<(x+width)/8;++col)key_word(key,row.cells[col]);
    }
    key_end(key);
}
void FtNativeVideo::palette_reset(){
    for(auto& b:blobs_)b=Blob{};
    std::memset(blob_heads_,255,sizeof blob_heads_);std::memset(cell_owner_,255,sizeof cell_owner_);
}
void FtNativeVideo::palette_erase(unsigned i){
    auto& b=blobs_[i];if(!b.count)return;
    uint16_t* link=&blob_heads_[b.hash&255];while(*link!=65535&&*link!=i)link=&blobs_[*link].next;
    if(*link==i)*link=b.next;
    for(unsigned c=b.cell;c<unsigned(b.cell+b.count);++c)cell_owner_[c]=65535;
    b=Blob{};
}
int FtNativeVideo::palette_allocate(unsigned count){
    for(;;){
        unsigned run=0;
        for(unsigned c=0;c<cells;++c){run=cell_owner_[c]==65535?run+1:0;if(run==count)return int(c+1-count);}
        // Вытесняем самый давний набор, не использованный в этом кадре.
        unsigned victim=cells;
        for(unsigned i=0;i<cells;++i)if(blobs_[i].count&&blobs_[i].used!=palette_frame_&&(victim==cells||blobs_[i].used<blobs_[victim].used))victim=i;
        if(victim==cells)return -1;
        palette_erase(victim);
    }
}
bool FtNativeVideo::blob(const MsVideoPlan& plan,const uint16_t* list,unsigned count,uint16_t& cell,bool& bright){
    if(count==1&&list[0]<plan.palette_count&&single_frame_[list[0]]==palette_frame_){
        cell=single_cell_[list[0]];bright=minimum_bright_pixels_&&palette_bright_[list[0]];return true;}
    alignas(4) uint32_t colors[256];
    uint32_t h=2166136261u;bright=false;
    for(unsigned s=0;s<count;++s){unsigned p=list[s];if(p>=plan.palette_count)return fail("NATIVE PALETTE INDEX");
        std::memcpy(colors+s*16,plan.palettes[p],64);colors[s*16]=0;
        for(unsigned i=1;i<16;++i)h=(h^colors[s*16+i])*16777619u;
        if(minimum_bright_pixels_&&palette_bright_[p])bright=true;
    }
    h=(h^count)*16777619u;
    for(uint16_t i=blob_heads_[h&255];i!=65535;i=blobs_[i].next){auto& b=blobs_[i];
        if(b.hash==h&&b.count==count&&!std::memcmp(arena_+b.cell*64u,colors,count*64)){b.used=palette_frame_;cell=b.cell;
            if(count==1){single_cell_[list[0]]=cell;single_frame_[list[0]]=palette_frame_;}return true;}}
    int at=palette_allocate(count);unsigned slot=0;
    while(slot<cells&&blobs_[slot].count)++slot;
    if(at<0||slot==cells)return fail("NATIVE PALETTE AREA");
    std::memcpy(arena_+unsigned(at)*64u,colors,count*64);
    blobs_[slot]={h,palette_frame_,uint16_t(at),uint16_t(count),blob_heads_[h&255]};blob_heads_[h&255]=uint16_t(slot);
    for(unsigned c=unsigned(at);c<unsigned(at)+count;++c)cell_owner_[c]=uint16_t(slot);
    cell=uint16_t(at);
    if(count==1){single_cell_[list[0]]=cell;single_frame_[list[0]]=palette_frame_;}
    return true;
}
uint64_t FtNativeVideo::cell_sum(const uint8_t* cell){
    uint32_t a=2166136261u,b=0x9e3779b9u;
    for(unsigned i=0;i<64;i+=4){uint32_t w;std::memcpy(&w,cell+i,4);a=(a^w)*16777619u;b=(b+w)*0x9e3779b1u;b^=b>>15;}
    return (uint64_t(a)<<32)|b;
}
bool FtNativeVideo::palette_sync(){
    // В банк записи попадают только ячейки наборов этого кадра, отличающиеся
    // от уже записанного. Короткие промежутки между ними передаются заодно:
    // одна запись дешевле нескольких.
    auto dirty=[&](unsigned c){uint16_t o=cell_owner_[c];
        return o!=65535&&blobs_[o].used==palette_frame_&&(!shadow_valid_[write_bank_][c]||cell_sum(arena_+c*64u)!=shadow_[write_bank_][c]);};
    uint32_t base=write_bank_*0x100000u;
    for(unsigned c=0;c<cells;){
        if(!dirty(c)){++c;continue;}
        unsigned end=c+1,gap=0;
        for(unsigned n=end;n<cells&&gap<=4;++n){if(dirty(n)){end=n+1;gap=0;}else ++gap;}
        unsigned bytes=(end-c)*64;
        if(!io_.upload(io_.context,base+c*64u,arena_+c*64u,bytes))return fail("NATIVE PALETTE WRITE");
        for(unsigned n=c;n<end;++n){shadow_[write_bank_][n]=cell_sum(arena_+n*64u);shadow_valid_[write_bank_][n]=1;}
        palette_upload_+=bytes;cursor_+=bytes;io_.service(io_.context);c=end;
    }
    return true;
}
bool FtNativeVideo::add_sprite(const MsVideoPlan& plan,unsigned index,unsigned top,unsigned height){
    const auto& strip=plan.strips[index];
    uint16_t list[16];uint8_t row_slot[64];
    unsigned count=sprite_slots(strip,top,height,list,row_slot);
    if(!count){
        if(height==1)return fail("NATIVE SPRITE PALETTES");
        unsigned half=height/2;return add_sprite(plan,index,top,half)&&add_sprite(plan,index,top+half,height-half);
    }
    if(part_count_==max_parts)return fail("NATIVE PART COUNT");
    auto& part=parts_[part_count_];
    part.strip=uint16_t(index);part.x=strip.x;part.y=uint8_t(strip.y+top);part.top=uint8_t(top);part.height=uint8_t(height);part.width=strip.width;part.fix=0;part.columns=1;part.group=0;
    bool bright=false;if(!blob(plan,list,count,part.palette,bright))return false;
    uint32_t key[6];sprite_key_native(strip,top,height,row_slot,key);
    if(!acquire_texture(key,part))return false;
    if(part.missing)missing_[miss_count_++]=uint16_t(part_count_);
    else {++cache_hits_;if(bright)bright_pixels_+=part.texture.bright;}
    ++part_count_;return true;
}
// Группа: столбцы шириной 16 вплотную. Их полосы могут стоять на разной
// высоте; текстура охватывает общую рамку top..top+height (не больше 64
// строк), строки столбца вне его полосы прозрачны.
void FtNativeVideo::group_frame(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns,unsigned& top,unsigned& height) const{
    unsigned lo=255,hi=0;
    for(unsigned c=0;c<columns;++c){const auto& s=plan.strips[strips[c]];if(s.y<lo)lo=s.y;if(unsigned(s.y+s.height)>hi)hi=s.y+s.height;}
    top=lo;height=hi>lo?hi-lo:0;
}
unsigned FtNativeVideo::group_slots(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns,unsigned top,unsigned height,uint16_t* list,uint8_t (*row_slot)[64]) const{
    unsigned count=0;
    for(unsigned c=0;c<columns;++c){const auto& strip=plan.strips[strips[c]];int off=int(strip.y)-int(top);
        for(unsigned y=0;y<height;++y){int sy=int(y)-off;
            if(sy<0||sy>=int(strip.height)){row_slot[c][y]=0;continue;} // прозрачная строка
            uint16_t p=strip.row_palettes[sy];
            if(sy&&p==strip.row_palettes[sy-1]){row_slot[c][y]=row_slot[c][y-1];continue;}
            unsigned s=0;while(s<count&&list[s]!=p)++s;
            if(s==count){if(count==16)return 0;list[count++]=p;}
            row_slot[c][y]=uint8_t(s);
        }
    }
    return count; // у каждого столбца есть хотя бы одна строка: 0 — только переполнение палитр
}
void FtNativeVideo::group_key(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns,unsigned top,unsigned height,uint8_t (*row_slot)[64],uint32_t* key) const{
    key_begin(key,4,columns|(height<<8));
    for(unsigned c=0;c<columns;++c){const auto& strip=plan.strips[strips[c]];int off=int(strip.y)-int(top);
        for(unsigned y=0;y<height;++y){int sy=int(y)-off;
            // Пустая строка: 0xFFFFFFFF не совпадает ни с одной строкой (слот <16 в старшем байте).
            key_word(key,sy<0||sy>=int(strip.height)?0xffffffffu:strip.rows[sy]|(uint32_t(row_slot[c][y])<<24));}}
    key_end(key);
}
bool FtNativeVideo::add_group(const MsVideoPlan& plan,const uint16_t* strips,unsigned columns){
    if(columns==1)return add_sprite(plan,strips[0],0,plan.strips[strips[0]].height);
    const auto& first=plan.strips[strips[0]];unsigned top,height;group_frame(plan,strips,columns,top,height);
    uint16_t list[16];uint8_t row_slot[max_columns][64];
    unsigned count=height<=64?group_slots(plan,strips,columns,top,height,list,row_slot):0;
    if(!count){unsigned half=columns/2;return add_group(plan,strips,half)&&add_group(plan,strips+half,columns-half);}
    if(part_count_==max_parts||group_used_+columns>sizeof group_strips_/sizeof group_strips_[0])return fail("NATIVE PART COUNT");
    auto& part=parts_[part_count_];
    part.strip=strips[0];part.x=first.x;part.y=uint8_t(top);part.top=0;part.height=uint8_t(height);part.width=uint8_t(16*columns);part.fix=0;
    part.columns=uint8_t(columns);part.group=uint16_t(group_used_);
    for(unsigned c=0;c<columns;++c)group_strips_[group_used_++]=strips[c];
    bool bright=false;if(!blob(plan,list,count,part.palette,bright))return false;
    uint32_t key[6];group_key(plan,strips,columns,top,height,row_slot,key);
    if(!acquire_texture(key,part))return false;
    if(part.missing)missing_[miss_count_++]=uint16_t(part_count_);
    else {++cache_hits_;if(bright)bright_pixels_+=part.texture.bright;}
    ++part_count_;return true;
}
bool FtNativeVideo::add_chain(const MsVideoPlan& plan,unsigned first,unsigned last,int dir){
    // Цепочка LSPC first..last. Если все столбцы полной ширины стоят вплотную
    // и нарезаны по высоте одинаково, полосы одного ряда объединяются в один
    // битмап. Столбцы цепочки не перекрываются, поэтому порядок внутри неё
    // не влияет на изображение; порядок относительно других объектов тот же.
    unsigned columns=last-first+1;
    bool rect=columns>=2&&columns<=32&&plan.first[first]!=MS_PLAN_NONE;
    for(unsigned n=first;rect&&n<=last;++n){
        uint16_t a=plan.first[first],b=plan.first[n];
        for(;a!=MS_PLAN_NONE&&b!=MS_PLAN_NONE;a=plan.strips[a].next,b=plan.strips[b].next){
            const auto& s0=plan.strips[a];const auto& s=plan.strips[b];
            if(s.width!=16||s0.width!=16||s.x!=s0.x+dir*int(16*(n-first))){rect=false;break;}
        }
        if(a!=MS_PLAN_NONE||b!=MS_PLAN_NONE)rect=false;
    }
    if(!rect){
        for(unsigned n=first;n<=last;++n)for(uint16_t at=plan.first[n];at!=MS_PLAN_NONE;at=plan.strips[at].next){
            const auto& strip=plan.strips[at];
            if(strip.x<312&&strip.x+strip.width>8&&!add_sprite(plan,at,0,strip.height))return false;
        }
        return true;
    }
    uint16_t band[32];for(unsigned n=first;n<=last;++n)band[n-first]=plan.first[n];
    while(band[0]!=MS_PLAN_NONE){
        uint16_t run[max_columns];unsigned count=0;
        // Группа собирается слева направо: при dir<0 (x убывает с номером
        // спрайта) столбцы цепочки обходятся с конца.
        for(unsigned c=0;c<columns;++c){const auto& s=plan.strips[band[dir>0?c:columns-1-c]];
            bool visible=s.x<312&&s.x+16>8;
            if(visible)run[count++]=band[dir>0?c:columns-1-c];
            if(count&&(!visible||count==group_limit_||c+1==columns)){if(!add_group(plan,run,count))return false;count=0;}
        }
        for(unsigned c=0;c<columns;++c)band[c]=plan.strips[band[c]].next;
    }
    return true;
}
bool FtNativeVideo::add_fix(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height){
    // Палитры FIX могут меняться по строкам растра; одна текстура требует
    // одинакового набора на всей своей высоте.
    for(unsigned y=1;y<height;++y)if(std::memcmp(plan.fix[top+y].palettes,plan.fix[top].palettes,sizeof plan.fix[top].palettes)){
        unsigned half=height/2;return add_fix(plan,x,top,width,half)&&add_fix(plan,x,top+half,width,height-half);
    }
    if(part_count_==max_parts)return fail("NATIVE PART COUNT");
    auto& part=parts_[part_count_];
    part.strip=0;part.x=int16_t(x);part.y=uint8_t(top);part.top=0;part.height=uint8_t(height);part.width=uint8_t(width);part.fix=1;part.columns=1;
    uint32_t key[6];fix_key_native(plan,x,top,width,height,key);
    if(fix_recording_){if(fix_part_count_<64){auto& f=fix_parts_[fix_part_count_++];f={uint16_t(x),uint16_t(top),uint16_t(width),uint16_t(height),{}};std::memcpy(f.key,key,sizeof key);}else fix_recording_=false;}
    if(fix_block_rec_){auto& b=*fix_block_rec_;if(b.count<8){auto& f=b.parts[b.count++];f={uint16_t(x),uint16_t(top),uint16_t(width),uint16_t(height),{}};std::memcpy(f.key,key,sizeof key);}else b.valid=false;}
    return add_fix_part(plan,FixPart{uint16_t(x),uint16_t(top),uint16_t(width),uint16_t(height),{key[0],key[1],key[2],key[3],key[4],key[5]}});
}
bool FtNativeVideo::add_fix_part(const MsVideoPlan& plan,const FixPart& f){
    if(part_count_==max_parts)return fail("NATIVE PART COUNT");
    unsigned x=f.x,top=f.top,width=f.width,height=f.height;
    auto& part=parts_[part_count_];
    part.strip=0;part.x=int16_t(x);part.y=uint8_t(top);part.top=0;part.height=uint8_t(height);part.width=uint8_t(width);part.fix=1;part.columns=1;
    if(!acquire_texture(f.key,part))return false;
    bool bright=false;part.palette=0;
    // Пустой блок шрифта не занимает место в области палитр.
    if(part.missing||part.texture.pixel_bytes){
        // У блоков FIX одного кадра обычно один и тот же набор палитр.
        if(fix_frame_==palette_frame_&&!std::memcmp(fix_ids_,plan.fix[top].palettes,sizeof fix_ids_)){part.palette=fix_cell_;bright=fix_bright_;}
        else{if(!blob(plan,plan.fix[top].palettes,16,part.palette,bright))return false;
            std::memcpy(fix_ids_,plan.fix[top].palettes,sizeof fix_ids_);fix_cell_=part.palette;fix_bright_=bright;fix_frame_=palette_frame_;}
    }
    if(part.missing)missing_[miss_count_++]=uint16_t(part_count_);
    else {++cache_hits_;if(bright)bright_pixels_+=part.texture.bright;}
    ++part_count_;return true;
}
#ifndef NG_TARGET
// Стенд: журнал нужных секторов DAT (512 байт) для статистики горячих секторов.
static void sector_trace(uint32_t address){
    static FILE* f=nullptr;static int checked=0;
    if(!checked){checked=1;if(const char* p=std::getenv("MS_SECTOR_TRACE"))f=std::fopen(p,"wb");}
    if(f){uint32_t s=address>>9;std::fwrite(&s,4,1,f);}
}
#endif
bool FtNativeVideo::want(AssetFrame frame,uint32_t address,unsigned& blocks,bool& busy){
#ifndef NG_TARGET
    sector_trace(address);
#endif
    uint32_t block=address/AsyncAssets::block_bytes;
    if(block==last_block_)return true;
    auto status=assets_.request(assets_.context,frame,block);
    if(status==AssetStatus::busy){busy=true;return false;}
    if(status!=AssetStatus::ready&&status!=AssetStatus::pending)return fail("NATIVE ASSET REQUEST");
    last_block_=block;++blocks;return true;
}
bool FtNativeVideo::request_part(AssetFrame frame,const Part& part,unsigned& blocks,bool& busy){
    last_block_=~0u;
    if(part.fix){
        for(unsigned y=0;y<part.height;++y){const auto& row=plan_->fix[part.y+y];uint32_t source=row.bios?fix_bios_:fix_cart_;
            for(unsigned col=part.x/8;col<unsigned(part.x+part.width)/8;++col)
                if(!want(frame,source+(row.cells[col]&4095)*64+((part.y+y+16)&7)*8,blocks,busy))return false;
        }
        return true;
    }
    for(unsigned c=0;c<part.columns;++c){
        const auto& strip=plan_->strips[part.columns>1?group_strips_[part.group+c]:part.strip];
        unsigned first=part.columns>1?0:part.top,end=part.columns>1?strip.height:part.top+part.height;
        for(unsigned y=first;y<end;++y){uint32_t row=strip.rows[y];
            if(!want(frame,c4_+(row&0x1ffff)*128+((row>>17)&15)*8,blocks,busy))return false;
        }
    }
    return true;
}
const uint8_t* FtNativeVideo::bytes_at(AssetFrame& frame,uint32_t address,bool streaming){
    uint32_t block=address/AsyncAssets::block_bytes;
    if(block!=last_block_||!last_view_){
        if(streaming){
            // A composite form can reference more input blocks than the entire
            // shared cache. Its output stays in wide_; only the current input
            // block needs pinning. Finished rows never retain source pointers.
            last_view_=nullptr;release(frame);frame=assets_.begin(assets_.context);
            if(!frame.serial){fail("NATIVE ASSET TICKETS");return nullptr;}
            AssetStatus state=AssetStatus::busy;
            for(unsigned tries=0;tries<10000&&io_.alive(io_.context);++tries){
                state=assets_.request(assets_.context,frame,block);
                if(state!=AssetStatus::busy)break;
                io_.pump(io_.context);
            }
            if(!io_.alive(io_.context)){fail("VIDEO CANCELLED");return nullptr;}
            if(state!=AssetStatus::ready&&state!=AssetStatus::pending){fail("NATIVE ASSET STREAM REQUEST");return nullptr;}
            if(!wait(frame))return nullptr;
        }
        last_view_=assets_.view(assets_.context,frame,block);last_block_=block;
        if(!last_view_){fail("NATIVE ASSET NOT READY");return nullptr;}
    }
    return last_view_+address%AsyncAssets::block_bytes;
}
bool FtNativeVideo::build_part(AssetFrame& frame,Part& part,bool streaming){
    uint32_t tb0=clock?clock():0;
    unsigned stride=part.fix?part.width:16u*part.columns,bytes=stride*part.height,used=0;
    uint8_t* indices_=wide_;
    std::memset(indices_,0,bytes);last_block_=~0u;last_view_=nullptr;
    unsigned full_width=part.width;
    uint32_t key[6];
    if(part.fix){
        fix_key_native(*plan_,part.x,part.y,part.width,part.height,key);
        for(unsigned y=0;y<part.height;++y){const auto& row=plan_->fix[part.y+y];uint32_t source=row.bios?fix_bios_:fix_cart_;
            for(unsigned col=0;col<part.width;col+=8){unsigned cell=row.cells[(part.x+col)/8];
                const uint8_t* pixels=bytes_at(frame,source+(cell&4095)*64+((part.y+y+16)&7)*8,streaming);if(!pixels)return false;
                for(unsigned i=0;i<8;++i){unsigned pen=pixels[i];if(pen>15)return fail("NATIVE FIX PIXEL DATA");
                    if(pen){indices_[y*stride+col+i]=uint8_t((cell>>12)*16+pen);++used;}}
            }
        }
    }else if(part.columns>1){
        const uint16_t* strips=group_strips_+part.group;
        uint16_t list[16];uint8_t row_slot[max_columns][64];
        if(!group_slots(*plan_,strips,part.columns,part.y,part.height,list,row_slot))return fail("NATIVE GROUP PALETTES");
        group_key(*plan_,strips,part.columns,part.y,part.height,row_slot,key);
        for(unsigned c=0;c<part.columns;++c){const auto& strip=plan_->strips[strips[c]];int off=int(strip.y)-int(part.y);
            for(unsigned y=0;y<part.height;++y){int sy=int(y)-off;if(sy<0||sy>=int(strip.height))continue;uint32_t row=strip.rows[sy];
                const uint8_t* packed=bytes_at(frame,c4_+(row&0x1ffff)*128+((row>>17)&15)*8,streaming);if(!packed)return false;
                uint8_t* out=indices_+y*stride+c*16;unsigned base=row_slot[c][y]*16u;
                for(unsigned x=0;x<16;++x){unsigned sx=(row&(1u<<21))?15-x:x,pen=(packed[sx/2]>>((sx&1)*4))&15;
                    if(pen){out[x]=uint8_t(base+pen);++used;}}
            }
        }
    }else{
        const auto& strip=plan_->strips[part.strip];
        uint16_t list[16];uint8_t row_slot[64];
        if(!sprite_slots(strip,part.top,part.height,list,row_slot))return fail("NATIVE SPRITE PALETTES");
        sprite_key_native(strip,part.top,part.height,row_slot,key);
        unsigned mask=ms_zoom_mask(strip.width);
        for(unsigned y=0;y<part.height;++y){uint32_t row=strip.rows[part.top+y];
            const uint8_t* packed=bytes_at(frame,c4_+(row&0x1ffff)*128+((row>>17)&15)*8,streaming);if(!packed)return false;
            unsigned out=0,base=row_slot[y]*16u;
            for(unsigned x=0;x<16;++x)if(mask&(1u<<x)){
                unsigned sx=(row&(1u<<21))?15-x:x,pen=(packed[sx/2]>>((sx&1)*4))&15;
                if(pen){indices_[y*16+out]=uint8_t(base+pen);++used;}
                ++out;
            }
        }
    }
    unsigned pixels=used?bytes:0;
    uint32_t tb1=clock?clock():0;
    // Один проход по строкам: границы непрозрачного [lo,hi), самый длинный
    // непрозрачный отрезок [ra,rb) и признак строки, непрозрачной целиком.
    // Из них — рамка текстуры, полосы рисования и закрывающий прямоугольник.
    uint8_t lo[64],hi[64],ra[64],rb[64];
    unsigned left=full_width,right=0,top=part.height,bottom=0,run_first=0,run_last=0,start=0;
    for(unsigned y=0;y<part.height;++y){
        const uint8_t* row=indices_+y*stride;
        unsigned a=0,b=full_width;
        while(a<b&&!row[a])++a;          // первая непрозрачная точка
        while(b>a&&!row[b-1])--b;        // за последней непрозрачной
        lo[y]=uint8_t(a);hi[y]=uint8_t(b);
        unsigned best_a=0,best_b=0,run=a;
        for(unsigned x=a;x<b;++x)if(!row[x]){if(x-run>best_b-best_a){best_a=run;best_b=x;}run=x+1;}
        if(b-run>best_b-best_a){best_a=run;best_b=b;}
        ra[y]=uint8_t(best_a);rb[y]=uint8_t(best_b);
        if(a<b){if(a<left)left=a;if(b>right)right=b;if(y<top)top=y;bottom=y+1;}
        bool full=a==0&&b==full_width&&best_a==0&&best_b==full_width;
        if(!full)start=y+1;
        else if(y+1-start>run_last-run_first){run_first=start;run_last=y+1;}
    }
    uint32_t geometry=used?left|(top<<8)|(right<<16)|(bottom<<24):0;
    uint8_t band[16]{};
    if(used){split_bands(lo,hi,part.height,band);opaque_rect(ra,rb,part.height,band+12);}
    uint32_t tb2=clock?clock():0;phase[8]+=tb1-tb0;phase[9]+=tb2-tb1;
#ifndef NG_TARGET
    // Офлайн-каталог: реальные формы собираются один раз на ПК. В игре
    // эти же индексы DMA загружает из DAT непосредственно в RAM_G.
    if(const char* path=std::getenv("MS_NATIVE_CATALOG")){
        static FILE* file=nullptr;static std::set<std::array<uint32_t,6>> seen;
        std::array<uint32_t,6> id;std::memcpy(id.data(),key,24);
        if(seen.insert(id).second){
            if(!file)file=std::fopen(path,"wb");if(!file)return fail("CATALOG OPEN");
            uint32_t header[16]{};std::memcpy(header,key,24);header[6]=pixels;header[7]=used;header[8]=geometry;header[9]=run_first|(run_last<<8);std::memcpy(header+10,band,16);
            if(std::fwrite(header,64,1,file)!=1||(pixels&&std::fwrite(indices_,1,pixels,file)!=pixels))return fail("CATALOG WRITE");std::fflush(file);
        }
    }
#endif
    if(!textures_.store(key,sizeof key,0,pixels,used,part.texture,geometry,run_first|(run_last<<8),band))return fail("NATIVE RAM_G CAPACITY");
    if(pixels){
        if(!io_.upload(io_.context,part.texture.source,indices_,pixels))return fail("NATIVE TEXTURE WRITE");
        cursor_+=pixels;io_.service(io_.context);
    }
    part.missing=0;
    return true;
}
unsigned FtNativeVideo::band_penalty=2000; // RTL: 1000..2500 почти одинаково, 600 и 5000 хуже
// Разрезка текстуры на полосы рисования. Ядро FT рисует плитками 64x16:
// прозрачная точка стоит столько же, сколько видимая (2 точки за такт), а
// каждая плитка, которую задевает битмап, — ещё ~18 тактов (настройка и слив
// конвейера). Одна исходная точка — 3.37x3.41 ~ 11.5 точек экрана ~ 5.75 такта.
// Динамическое программирование выбирает до трёх полос с плотными границами
// слева/справа; пустые строки между полосами не рисуются. Разрезы — только
// на сменах границ строк (серии одинаковых строк делить невыгодно), не более
// 24 мест; иначе — каждые 4 строки.
void FtNativeVideo::split_bands(const uint8_t* lo,const uint8_t* hi,unsigned height,uint8_t* band){
    uint8_t cut[66];unsigned cuts=0;cut[cuts++]=0;
    for(unsigned y=1;y<height;++y)if(lo[y]!=lo[y-1]||hi[y]!=hi[y-1]){if(cuts==25)break;cut[cuts++]=uint8_t(y);}
    if(cuts==25){cuts=0;for(unsigned y=0;y<height;y+=4)cut[cuts++]=uint8_t(y);}
    cut[cuts]=uint8_t(height);
    // Отрезок [cut[s],cut[s+1]): границы и пустота.
    uint8_t sl[65],sr[65];bool empty[65];
    for(unsigned s=0;s<cuts;++s){unsigned l=255,r=0;
        for(unsigned y=cut[s];y<cut[s+1];++y)if(hi[y]>lo[y]){if(lo[y]<l)l=lo[y];if(hi[y]>r)r=hi[y];}
        sl[s]=uint8_t(l);sr[s]=uint8_t(r);empty[s]=r<=l;}
    // Стоимость полосы строк rows шириной w, в тактах*16.
    auto cost=[](unsigned rows,unsigned w)->uint32_t{
        uint32_t tx=w*337/6400+1,ty=rows*341/1600+1;
        return rows*w*92+tx*ty*18*16+band_penalty*16;}; // 92 = 5.75*16
    constexpr uint32_t inf=0xffffffffu;
    uint32_t f[4][66];uint8_t from[4][66];bool skip[4][66];
    for(unsigned k=0;k<4;++k)for(unsigned j=0;j<=cuts;++j){f[k][j]=inf;from[k][j]=0;skip[k][j]=false;}
    f[0][0]=0;for(unsigned j=1;j<=cuts;++j)if(f[0][j-1]!=inf&&empty[j-1]){f[0][j]=0;skip[0][j]=true;}
    for(unsigned k=1;k<4;++k)for(unsigned j=1;j<=cuts;++j){
        if(empty[j-1]&&f[k][j-1]!=inf){f[k][j]=f[k][j-1];skip[k][j]=true;}
        unsigned l=255,r=0;
        for(unsigned i=j;i-->0;){if(!empty[i]){if(sl[i]<l)l=sl[i];if(sr[i]>r)r=sr[i];}
            if(f[k-1][i]==inf||r<=l)continue;
            uint32_t c=f[k-1][i]+cost(cut[j]-cut[i],r-l);
            if(c<f[k][j]){f[k][j]=c;from[k][j]=uint8_t(i);skip[k][j]=false;}
        }
    }
    unsigned k=1;for(unsigned n=2;n<4;++n)if(f[n][cuts]<f[k][cuts])k=n;
    unsigned j=cuts,b=0;uint8_t found[3][4];
    while(j&&k){if(skip[k][j]){--j;continue;}
        unsigned i=from[k][j],l=255,r=0;for(unsigned s=i;s<j;++s)if(!empty[s]){if(sl[s]<l)l=sl[s];if(sr[s]>r)r=sr[s];}
        // Полосу ужимаем до непустых строк.
        unsigned t=cut[i],e=cut[j];while(t<e&&hi[t]<=lo[t])++t;while(e>t&&hi[e-1]<=lo[e-1])--e;
        found[b][0]=uint8_t(t);found[b][1]=uint8_t(e);found[b][2]=uint8_t(l);found[b][3]=uint8_t(r);++b;j=i;--k;}
    for(unsigned n=0;n<b;++n)std::memcpy(band+n*4,found[b-1-n],4); // сверху вниз
}
// Закрывающий прямоугольник: строки [y0,y1) и пересечение их самых длинных
// непрозрачных отрезков — он целиком непрозрачен; берётся наибольший.
void FtNativeVideo::opaque_rect(const uint8_t* ra,const uint8_t* rb,unsigned height,uint8_t* rect){
    unsigned best=0;
    for(unsigned y0=0;y0<height;++y0){unsigned a=ra[y0],b=rb[y0];
        for(unsigned y1=y0;y1<height&&a<b;++y1){
            if(ra[y1]>a)a=ra[y1];
            if(rb[y1]<b)b=rb[y1];
            if(a>=b)break;
            unsigned area=(y1+1-y0)*(b-a);
            if(area>best){best=area;rect[0]=uint8_t(y0);rect[1]=uint8_t(y1+1);rect[2]=uint8_t(a);rect[3]=uint8_t(b);}
        }
    }
}
bool FtNativeVideo::load_missing(){
    VideoRange hints[128];unsigned hint_count=0;
    for(unsigned n=0;n<miss_count_;++n){const auto& p=parts_[missing_[n]];if(p.missing==2&&hint_count<128)hints[hint_count++]={p.catalog_offset,p.texture.pixel_bytes};}
    if(hint_count&&io_.prefetch)io_.prefetch(io_.context,hints,hint_count);
    for(unsigned n=0;n<miss_count_;++n){auto& p=parts_[missing_[n]];
        if(p.missing==2){if(!io_.direct_graphics||!io_.direct_graphics(io_.context,p.catalog_offset,p.texture.source,p.texture.pixel_bytes))return fail("EVO GPU DMA");
            direct_bytes_+=p.texture.pixel_bytes;p.missing=0;}
    }
    unsigned i=0;
    while(i<miss_count_&&ok_){
        while(i<miss_count_&&!parts_[missing_[i]].missing)++i;
        if(i==miss_count_)break;
        AssetFrame ticket=assets_.begin(assets_.context);
        if(!ticket.serial)return fail("NATIVE ASSET TICKETS");
        unsigned blocks=0,j=i;bool streaming=false;
        for(;j<miss_count_;++j){
            bool busy=false;
            if(!parts_[missing_[j]].missing)continue;
            if(!request_part(ticket,parts_[missing_[j]],blocks,busy)){
                if(!busy){release(ticket);return false;}
                if(j==i)streaming=true;
                break;
            }
            if(blocks>=batch_blocks_){++j;break;}
        }
        if(streaming){
            if(!build_part(ticket,parts_[missing_[i]],true)){release(ticket);return false;}
            release(ticket);++i;continue;
        }
        if(!wait(ticket)){release(ticket);return false;}
        for(unsigned k=i;k<j;++k)if(parts_[missing_[k]].missing&&!build_part(ticket,parts_[missing_[k]])){release(ticket);return false;}
        release(ticket);i=j;
    }
    return ok_;
}
namespace {
// Маска точек [a,b) в словах 32 точки; полоса шириной до 64 задевает до 3 слов.
struct SpanMask {unsigned first,count;uint32_t bits[6];};
unsigned first_bit(uint32_t value){
#ifdef _MSC_VER
    unsigned long bit;_BitScanForward(&bit,value);return unsigned(bit);
#else
    return unsigned(__builtin_ctz(value));
#endif
}
unsigned last_bit(uint32_t value){
#ifdef _MSC_VER
    unsigned long bit;_BitScanReverse(&bit,value);return unsigned(bit)+1;
#else
    return 32u-unsigned(__builtin_clz(value));
#endif
}
SpanMask span_mask(int a,int b){
    SpanMask m{unsigned(a)>>5,0,{0,0,0,0,0,0}};
    for(unsigned w=m.first;w<10&&int(w*32)<b;++w){
        int lo=a>int(w*32)?a-int(w*32):0,hi=b<int(w*32+32)?b-int(w*32):32;
        m.bits[m.count++]=(hi>=32?~0u:((1u<<hi)-1))&~((1u<<lo)-1);
    }
    return m;
}
}
void FtNativeVideo::occlusion(){
    // Проход от переднего слоя к заднему. Строка полосы не рисуется, если
    // её закрывают непрозрачные строки более поздних (верхних) полос.
    // Занятость строки экрана хранится масками: проверка и отметка полосы
    // стоят 1-3 операции на строку.
    std::memset(cover_,0,sizeof cover_);
    for(auto& row:cover_){row[0]=0xffu;row[9]=0xff000000u;} // невидимые края 0..7 и 312..319
    for(unsigned i=part_count_;i-->0;){auto& p=parts_[i];const auto& t=p.texture;
        p.visible_top=p.visible_bottom=0;
        if(!t.pixel_bytes)continue;
        unsigned left=t.geometry&255,top=(t.geometry>>8)&255,right=(t.geometry>>16)&255,bottom=t.geometry>>24;
        int a=p.x+int(left),b=p.x+int(right);if(a<0)a=0;if(b>320)b=320;
        if(a>=b)continue;
        // Строки [top,bottom) столбцов [a,b) экрана, не закрытые сверху.
        auto trim=[&](int& a,int& b,unsigned& top,unsigned& bottom){
            if(!culling_)return;
            SpanMask m=span_mask(a,b);
            auto hidden=[&](unsigned y){const uint32_t* row=cover_[y]+m.first;
                for(unsigned k=0;k<m.count;++k){if((row[k]&m.bits[k])!=m.bits[k])return false;}
                return true;};
            while(top<bottom&&hidden(p.y+top))++top;
            while(bottom>top&&hidden(p.y+bottom-1))--bottom;
            if(top>=bottom)return;
            // A column can be clipped only when every remaining source row
            // is covered. AND the foreground masks, retaining holes inside
            // the rectangle. Source pixels and their sample grid stay intact.
            uint32_t all[6];for(unsigned k=0;k<m.count;++k)all[k]=m.bits[k];
            for(unsigned y=top;y<bottom;++y){const uint32_t* row=cover_[p.y+y]+m.first;
                for(unsigned k=0;k<m.count;++k)all[k]&=row[k];}
            int left=b,right=a;
            for(unsigned k=0;k<m.count;++k){uint32_t visible=m.bits[k]&~all[k];if(!visible)continue;
                int first=int((m.first+k)*32+first_bit(visible)),last=int((m.first+k)*32+last_bit(visible));
                if(first<left)left=first;
                if(last>right)right=last;}
            a=left;b=right;
        };
        trim(a,b,top,bottom);
        p.visible_top=uint8_t(top);p.visible_bottom=uint8_t(bottom);
        p.visible_left=uint8_t(a-p.x);p.visible_right=uint8_t(b-p.x);
        for(unsigned n=0;n<3;++n){const uint8_t* s=t.band+n*4;unsigned bt=s[0]>top?s[0]:top,bb=s[1]<bottom?s[1]:bottom;
            int ba=p.x+int(s[2]),be=p.x+int(s[3]);if(ba<0)ba=0;if(be>320)be=320;
            if(s[1]<=s[0]||bt>=bb||ba>=be){p.band_top[n]=p.band_bottom[n]=0;continue;}
            trim(ba,be,bt,bb);p.band_top[n]=uint8_t(bt);p.band_bottom[n]=uint8_t(bb);
            p.band_left[n]=uint8_t(ba-p.x);p.band_right[n]=uint8_t(be-p.x);
#ifndef NG_TARGET
            // Стенд: оценка предела — строка полосы, обрезанная до незакрытой части.
            if(std::getenv("MS_ORACLE"))for(unsigned y=bt;y<bb;++y){int l=ba,r=be;
                auto covered=[&](int x){return (cover_[p.y+y][x>>5]>>(x&31))&1;};
                while(l<r&&covered(l))++l;while(r>l&&covered(r-1))--r;
                oracle_now_+=unsigned(be-ba);oracle_ideal_+=unsigned(r-l);}
#endif
        }
        auto cover=[&](unsigned first,unsigned last,int a,int b){
            if(a<0)a=0;
            if(b>320)b=320;
            if(first>=last||a>=b)return;
            SpanMask m=span_mask(a,b);
            for(unsigned y=first;y<last;++y){uint32_t* row=cover_[p.y+y]+m.first;for(unsigned k=0;k<m.count;++k)row[k]|=m.bits[k];}};
        cover(t.format&255,t.format>>8,p.x,p.x+p.width);           // строки, непрозрачные во всю ширину
        cover(t.band[12],t.band[13],p.x+t.band[14],p.x+t.band[15]); // наибольший непрозрачный прямоугольник

    }
}
void FtNativeVideo::draw_part(const Part& part){
    const auto& t=part.texture;if(!t.pixel_bytes||part.visible_top>=part.visible_bottom)return;
    bool banded=false;
    for(unsigned b=0;b<3;++b){const uint8_t* s=t.band+b*4;if(s[1]<=s[0])continue;banded=true;
        if(part.band_top[b]<part.band_bottom[b])draw_box(part,part.band_left[b],part.band_right[b],part.band_top[b],part.band_bottom[b]);}
    if(!banded)draw_box(part,part.visible_left,part.visible_right,part.visible_top,part.visible_bottom);
}
// Прямоугольник текстуры: столбцы [crop_left,crop_right), строки [row_top,row_bottom).
void FtNativeVideo::draw_box(const Part& part,unsigned crop_left,unsigned crop_right,unsigned row_top,unsigned row_bottom){
    const auto& t=part.texture;
    int x0=part.x+int(crop_left),y0=part.y+int(row_top);
    unsigned width=crop_right-crop_left,height=row_bottom-row_top;
    int left=edge_x(x0),right=edge_x(x0+int(width)),top=edge_y(y0),bottom=edge_y(y0+int(height));
    if(right<=0||left>=1024||bottom<=0||top>=768||right<=left||bottom<=top)return;
    unsigned stride=part.fix?part.width:16u*part.columns;
    uint32_t source=t.source+row_top*stride+crop_left;
    if(io_.resource){io_.resource(io_.context,t.source,t.pixel_bytes);io_.resource(io_.context,write_bank_*0x100000u+part.palette*64u,64);}
    if(stride_!=stride){stride_=stride;emit(0x07000000u|(16u<<19)|(stride<<9)|64);}
    emit(0x17000000u|unsigned(phase_x(x0)));emit(0x1a000000u|unsigned(phase_y(y0)));
    emit(0x01000000u|source);emit(0x2a000000u|(write_bank_*0x100000u+part.palette*64u));
    emit(0x08000000u|(unsigned(right-left)<<9)|unsigned(bottom-top));
    emit(0x40000000u|((uint32_t(left*16)&32767)<<15)|(uint32_t(top*16)&32767));
    int cl=left<0?0:left,cr=right>1024?1024:right,ct=top<0?0:top,cb=bottom>768?768:bottom;
    drawn_pixels_+=unsigned(cr-cl)*unsigned(cb-ct);
}
void FtNativeVideo::backdrop_bands(const MsVideoPlan& plan){
    struct Band {unsigned first,last;uint32_t color;} bands[32];unsigned count=0;
    for(unsigned sy=0;sy<768;++sy){int v=(75*(int(sy)-2)+37)>>8;if(v<0)v=0;if(v>223)v=223;
        uint32_t c=plan.backdrop[v]&0xffffff;
        if(count&&bands[count-1].color==c){bands[count-1].last=sy+1;continue;}
        if(count==32){bands[count-1].last=768;break;}
        bands[count++]={sy,sy+1,c};
    }
    emit(0x02000000u|bands[0].color);emit(0x1b000000);emit(0x1c400300);emit(0x26000007);
    for(unsigned i=1;i<count;++i)if(bands[i].color!=bands[0].color){const auto& b=bands[i];
        emit(0x1b000000u|b.first);emit(0x1c400000u|(b.last-b.first));
        emit(0x02000000u|b.color);emit(0x26000004u);
    }
    if(count>1){emit(0x1b000000);emit(0x1c400300);}
}
bool FtNativeVideo::frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels){
    if(build_frame(plan,minimum_bright_pixels))return true;
    if(!std::strcmp(error_,"NATIVE PALETTE AREA")){palette_reset();return build_frame(plan,minimum_bright_pixels);}
    if(std::strcmp(error_,"NATIVE RAM_G CAPACITY"))return false;
    // Освобождаем только ресурсы, которых нет в двух показанных поколениях.
    if(io_.fence&&!io_.fence(io_.context))return false;
    textures_.clear_bank(write_bank_);
    return build_frame(plan,minimum_bright_pixels);
}
bool FtNativeVideo::build_frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels){
    ok_=true;error_="";words_=cursor_=0;presented_=false;minimum_bright_pixels_=minimum_bright_pixels;bright_pixels_=0;
    dl_state_valid_=0;part_count_=miss_count_=0;palette_upload_=direct_bytes_=0;++palette_frame_;cache_hits_=copy_bytes_=0;stride_=0;
    scene_count_=program_count_=0;
    if(io_.frame_begin)io_.frame_begin(io_.context);
    if(plan.failed||plan.strip_count>MS_PLAN_STRIPS||plan.palette_count>MS_PLAN_PALETTES)return fail("INVALID NATIVE SNAPSHOT");
    // Одна смена может быть в ожидании. Две опубликованные генерации
    // защищены кэшем: пока SLOT1 рисует предыдущую, CPU готовит следующую.
    // Ожидание обязательно перед CMD_DLSTART в present(), а не здесь.
    uint32_t t0=clock?clock():0;
    write_bank_=(bank_+1)%3;textures_.begin(write_bank_,arena_bytes);plan_=&plan;
    backdrop_bands(plan);
    uint32_t tb=clock?clock():0;phase[5]+=tb-t0;
    if(minimum_bright_pixels_)for(unsigned p=0;p<plan.palette_count;++p){bool b=false;
        for(unsigned pen=1;pen<16&&!b;++pen)b=bright_color(plan.palettes[p][pen]);
        palette_bright_[p]=b;}
    unsigned visited=0;group_used_=0;
    for(unsigned sprite=0;sprite<381;++sprite){unsigned guard=0;
        for(uint16_t at=plan.first[sprite];at!=MS_PLAN_NONE;at=plan.strips[at].next)
            if(at>=plan.strip_count||++visited>plan.strip_count||++guard>plan.strip_count)return fail("NATIVE SPRITE CHAIN");
    }
    if(visited!=plan.strip_count)return fail("INCOMPLETE NATIVE PLAN");
#ifndef NG_TARGET
    if(const char* dump=std::getenv("MS_PLAN_DUMP"))if(FILE* f=std::fopen(dump,"w")){ // стенд: план кадра для разбора
        for(unsigned s=0;s<381;++s)if(plan.first[s]!=MS_PLAN_NONE){std::fprintf(f,"%u:",s);
            for(uint16_t at=plan.first[s];at!=MS_PLAN_NONE;at=plan.strips[at].next){const auto& q=plan.strips[at];std::fprintf(f," (%d,%u,%u,%u)",q.x,q.y,q.width,q.height);}
            std::fprintf(f,"\n");}
        std::fclose(f);}
#endif
    // Ряды столбцов фона: подряд идущие спрайты полной ширины, стоящие
    // вплотную (x+16) с одинаковой нарезкой по высоте, рисуются вместе.
    auto column_fits=[&](unsigned first,unsigned n,int dir){
        uint16_t a=plan.first[first],b=plan.first[n];
        if(a==MS_PLAN_NONE)return false;
        for(;a!=MS_PLAN_NONE&&b!=MS_PLAN_NONE;a=plan.strips[a].next,b=plan.strips[b].next){
            const auto& s0=plan.strips[a];const auto& s=plan.strips[b];
            if(s.width!=16||s0.width!=16||s.x!=s0.x+dir*int(16*(n-first)))return false;
        }
        return a==MS_PLAN_NONE&&b==MS_PLAN_NONE;
    };
    for(unsigned sprite=0;sprite<381;){
        // Столбцы стоят вплотную слева направо (dir=1) или справа налево (dir=-1).
        unsigned last=sprite;int dir=1;
        if(sprite+1<381&&!column_fits(sprite,sprite+1,1)&&column_fits(sprite,sprite+1,-1))dir=-1;
        while(last+1<381&&last+1-sprite<32&&column_fits(sprite,last+1,dir))++last;
        current_program_=sprite;
        if(!add_chain(plan,sprite,last,dir))return false;
        sprite=last+1;
    }
    uint32_t ts=clock?clock():0;phase[6]+=ts-tb;
    // Слой FIX тот же, что в прошлом кадре: этот же буфер снимка, следующий
    // (или тот же — повтор кадра) номер и ни одной изменённой строки.
    current_program_=381;
    bool fix_same=fix_prev_valid_&&fix_plan_==&plan&&(plan.capture_serial==fix_serial_+1||plan.capture_serial==fix_serial_);
    if(fix_same&&plan.capture_serial!=fix_serial_)for(uint32_t w:plan.fix_dirty)if(w){fix_same=false;break;}
    // Цепочка снимков: изменённые строки известны точно (следующий снимок
    // того же буфера) — по ним решается, какие блоки пересобрать.
    fix_plan_chain_=fix_plan_==&plan&&plan.capture_serial==fix_serial_+1;
    fix_plan_=&plan;fix_serial_=plan.capture_serial;
    if(fix_same){
        for(unsigned i=0;i<fix_part_count_;++i)if(!add_fix_part(plan,fix_parts_[i]))return false;
    }else{
        fix_part_count_=0;fix_recording_=true;fix_prev_valid_=false; // недописанный список не годится для повтора
        // Блоки FIX 128x64 (последний в ряду 64): меньше битмапов на строку FT.
        // Блок, строки которого не изменились (fix_dirty от логики), берёт
        // прежние части и ключи; пересобираются только блоки изменённых строк.
        bool chained=fix_plan_chain_;unsigned block=0;
        for(unsigned top=0;top<224;top+=64)for(unsigned x=0;x<320;x+=128,++block){unsigned height=224-top;if(height>64)height=64;
            unsigned width=x+128<=320?128:320-x;auto& b=fix_blocks_[block];
            bool same=chained&&b.valid;
            for(unsigned y=top;same&&y<top+height;y+=32-(y&31)){uint32_t w=plan.fix_dirty[y>>5];
                unsigned lo=y&31,hi=(top+height-(y&~31u))<32?(top+height-(y&~31u)):32;
                uint32_t mask=(hi>=32?~0u:((1u<<hi)-1))&~((1u<<lo)-1);if(w&mask)same=false;}
            if(same){for(unsigned i=0;i<b.count;++i){if(!add_fix_part(plan,b.parts[i]))return false;
                    if(fix_recording_){if(fix_part_count_<64)fix_parts_[fix_part_count_++]=b.parts[i];else fix_recording_=false;}}
                continue;}
            b.count=0;b.valid=true;fix_block_rec_=&b;
            bool ok=add_fix(plan,x,top,width,height);fix_block_rec_=nullptr;
            if(!ok){b.valid=false;return false;}}
        fix_prev_valid_=fix_recording_;fix_recording_=false;
    }
    uint32_t t1=clock?clock():0;phase[7]+=t1-ts;
    if(miss_count_&&!load_missing())return false;
    uint32_t t2=clock?clock():0;
    if(minimum_bright_pixels_)for(unsigned i=0;i<miss_count_;++i)bright_pixels_+=parts_[missing_[i]].texture.bright;
    // Палитры кадра: одна запись, и только если содержимое области изменилось.
    if(!palette_sync())return false;
    uint32_t t3=clock?clock():0;
    // Всё нужное из снимка уже перенесено в части кадра и область палитр.
    plan_=nullptr;if(io_.snapshot_done)io_.snapshot_done(io_.context);
    emit(0x04ffffff);emit(0x100000ff);emit(0x2000000f);emit(0x09000700);emit(0x0b000014);emit(0x05000000);
    emit(0x28000000);emit(0x29000000);
    emit(0x15000000u|76);emit(0x16000000);emit(0x18000000);emit(0x19000000u|75);
    emit(0x1f000001);
    occlusion();drawn_pixels_=0;
    uint32_t t4=clock?clock():0;
    scene_[scene_count_++]={0,dl_,words_,0,0};
    unsigned object_start=words_;int object_x=0,object_y=0;bool scene_ok=io_.present_scene!=nullptr;
    for(unsigned i=0;i<part_count_&&ok_;++i){
        if(!i||parts_[i].program!=parts_[i-1].program){
            if(i&&scene_ok)scene_ok=object_program(object_start,object_x,object_y);
            object_start=words_;object_x=edge_x(parts_[i].x)*16;object_y=edge_y(parts_[i].y)*16;
        }
        draw_part(parts_[i]);
    }
    if(part_count_&&scene_ok)scene_ok=object_program(object_start,object_x,object_y);
    uint32_t t5=clock?clock():0;
    phase[0]+=t1-t0;phase[1]+=t2-t1;phase[2]+=t3-t2;phase[3]+=t4-t3;phase[4]+=t5-t4;
    unsigned end=words_;emit(0x21000000);emit(0);
    scene_[scene_count_++]={0,dl_+end,1,0,0};
    if(!ok_)return false;
    if(io_.fence&&!io_.fence(io_.context))return fail("NATIVE SLOT1 FENCE");
    if(bright_pixels_<minimum_bright_pixels_||drawn_pixels_<minimum_bright_pixels_)return true;
    if(scene_ok&&words_+2*program_count_+2<=2048){
        if(!io_.present_scene(io_.context,scene_,scene_count_))return fail("GPU PROGRAM PRESENT");
        words_+=2*program_count_+2;
    }else{program_count_=0;if(!io_.present(io_.context,dl_,words_))return fail("NATIVE PRESENT");}
    textures_.submitted();bank_=write_bank_;presented_=true;return true;
}
bool FtNativeVideo::object_program(unsigned first,int x,int y){
    unsigned count=words_-first;if(!count)return true;
    if(count*4>sizeof wide_||scene_count_>=max_parts+2)return false;
    int min_x=32767,max_x=-32768,min_y=32767,max_y=-32768;
    auto coord=[](uint32_t w){int n=int(w&32767);return n&16384?n-32768:n;};
    for(unsigned i=first;i<words_;++i)if(dl_[i]>>30==1){int a=coord(dl_[i]>>15),b=coord(dl_[i]);
        if(a<min_x)min_x=a;
        if(a>max_x)max_x=a;
        if(b<min_y)min_y=b;
        if(b>max_y)max_y=b;}
    if(min_x<=max_x){if(x<max_x-16383)x=max_x-16383;if(x>min_x+16384)x=min_x+16384;
        if(y<max_y-16383)y=max_y-16383;
        if(y>min_y+16384)y=min_y+16384;}
    uint32_t key[6]={0x4e47504c,count,2166136261u,0x9e3779b9u,0x85ebca6bu,0xc2b2ae35u};
    auto* program=reinterpret_cast<uint32_t*>(wide_);
    for(unsigned i=0;i<count;++i){uint32_t w=dl_[first+i];if(w>>30==1){int a=coord(w>>15)-x,b=coord(w)-y;
            w=0x40000000u|((uint32_t(a)&32767)<<15)|(uint32_t(b)&32767);}
        program[i]=w;key[2]=(key[2]^w)*16777619u;key[3]=(key[3]+w)*0x9e3779b1u;
        key[4]^=w+0x9e3779b9u+(key[4]<<6)+(key[4]>>2);key[5]=(key[5]^((w<<13)|(w>>19)))*0x85ebca6bu;}
    FtTextureCache::Texture t;
    if(!textures_.find(key,sizeof key,t)){
        if(!textures_.store(key,sizeof key,0,count*4,0,t))return false;
        if(!io_.upload(io_.context,t.source,program,count*4))return fail("GPU PROGRAM WRITE");
        cursor_+=count*4;}
    if(io_.resource)io_.resource(io_.context,t.source,count*4);
    scene_[scene_count_++]={t.source,dl_+first,count,x,y};++program_count_;return true;
}
}
