// SPDX-License-Identifier: MIT
#include "ft_hq_video.h"
#include "graphics_layout.h"
#include "hq_color.h"
#include <cstring>
namespace mslug {
bool FtHqVideo::start(VideoIo io,VideoAssets assets,AssetReader reader,uint32_t offset,uint32_t bytes) {
    if(!FtVideo::start(io,assets,0,0,0))return false;
    textures_.shared(true);
    compact_dl_=true;
    std::memset(pair_heads_,255,sizeof pair_heads_);for(auto& m:pair_meta_)m=PairMeta{};
    pair_epoch_=pair_token_[0]=pair_token_[1]=negative_at_=0;std::memset(negative_keys_,0,sizeof negative_keys_);
    for(auto& m:mixes_)m=Mix{};
    if(!hq_.start(reader,assets,io,offset,bytes)){error_=hq_.error();return false;}
    return true;
}
uint32_t FtHqVideo::color(const MsVideoPlan& plan,unsigned palette,uint16_t pair) {
    if(!pair)return 0;
    uint32_t id=palette_ids_[palette];auto& m=mixes_[(pair*2654435761u^id)&511];
    if(m.palette==id&&m.pair==pair)return m.color;
    const uint32_t out=hq_argb8888(plan.palettes[palette],pair);
    m.palette=id;m.pair=pair;m.color=out;return out;
}
void FtHqVideo::vertex_hq(int x,int y) {
    emit(0x40000000u|((uint32_t(hq_vertex_x(x))&32767)<<15)|(uint32_t(hq_vertex(y))&32767));
}
uint16_t FtHqVideo::argb4444(uint32_t c) {
    // Округление как в R-Type VDAC4; нулевой alpha имеет общий индекс 0.
    unsigned a=((c>>24)*15+127)/255;if(!a)return 0;
    unsigned r=(((c>>16)&255)*15+127)/254,g=(((c>>8)&255)*15+127)/254,b=((c&255)*15+127)/254;
    return uint16_t((a<<12)|(r<<8)|(g<<4)|b);
}
unsigned FtHqVideo::pack_palette(unsigned count,unsigned format) {
    unsigned bytes=count*4;
    // Сохраняем исходные границы частей: выбор другого разбиения менял
    // фазу исходной HQ-строки на стыке. Округляем только готовую палитру.
    auto* packed=reinterpret_cast<uint8_t*>(colors_.rgba);
    if(format==15){
        for(unsigned i=0;i<count;++i){uint32_t c=argb4444(colors_.rgba[i]);packed[i*2]=uint8_t(c);packed[i*2+1]=uint8_t(c>>8);}
        bytes=count*2;
    }
    // Строка P8 и её начало занимают целые 32-байтовые линии кэша SLOT1.
    unsigned aligned=(bytes+31)&~31u;std::memset(packed+bytes,0,aligned-bytes);return aligned;
}
void FtHqVideo::pixel_layout(unsigned stride,unsigned format) {
    if(stride_==stride&&layout_format_==format)return;
    stride_=stride;layout_format_=format;emit(0x07000000u|(format<<19)|(stride<<9)|144);
}
bool FtHqVideo::draw(const FtTextureCache::Texture& t,unsigned width,unsigned height,int x,int y) {
    if(!t.pixel_bytes)return true;
    if(io_.resource){if(t.palette_bytes)io_.resource(io_.context,t.palette,t.palette_bytes);io_.resource(io_.context,t.source,t.pixel_bytes);}
    if(t.geometry){x+=t.geometry&255;y+=(t.geometry>>8)&255;width=(t.geometry>>16)&255;height=t.geometry>>24;}
    if(hq_edge_x(x)>=1024||hq_edge_x(x+int(width))<=0)return true;
    bright_pixels_+=t.bright;pixel_layout((width+31)&~31u,t.format);
    unsigned phase=unsigned(hq_phase_x(x));if(phase_x_!=phase){emit(0x17000000u|phase);phase_x_=phase;}
    emit(0x01000000|t.source);emit(0x2a000000|t.palette);
    unsigned w=hq_edge_x(x+int(width))-hq_edge_x(x),h=hq_edge(y+int(height))-hq_edge(y);
    emit(0x08000000u|(w<<9)|h);vertex_hq(x,y);return ok_;
}
bool FtHqVideo::put(const void* key,unsigned key_bytes,unsigned width,unsigned height,unsigned stride,int x,int y,unsigned format) {
    unsigned left=width,top=height,right=0,bottom=0,bright=0,geometry=0;
    for(unsigned row=0;row<height;++row)for(unsigned col=0;col<width;++col)if(unsigned pen=pixels_[row*stride+col]){
        if(col<left)left=col;
        if(row<top)top=row;
        if(col+1>right)right=col+1;
        if(row+1>bottom)bottom=row+1;
        if(minimum_bright_pixels_&&bright<1024){uint32_t c=colors_.rgba[pen];
            if(((c>>16)&255)>=64||((c>>8)&255)>=64||(c&255)>=64)++bright;}
    }
    unsigned pixels=0,palette=0;
    if(right){unsigned w=right-left,h=bottom-top,packed=(w+31)&~31u;
        // Сначала уплотняем, затем расширяем снизу вверх: при zoom ширина
        // исходной строки бывает меньше новой 32-байтовой строки.
        for(unsigned row=0;row<h;++row)std::memmove(pixels_+row*w,pixels_+(top+row)*stride+left,w);
        for(unsigned row=h;row-->0;){std::memmove(pixels_+row*packed,pixels_+row*w,w);std::memset(pixels_+row*packed+w,0,packed-w);}
        pixels=packed*h;palette=pack_palette(colors_.count,format);geometry=left|(top<<8)|(w<<16)|(h<<24);
    }
    FtTextureCache::Texture texture;
    if(!textures_.store(key,key_bytes,palette,pixels,bright,texture,geometry,format))return fail("HQ RAM_G CAPACITY");
    if(pixels) {
        if(!io_.upload(io_.context,texture.palette,colors_.rgba,palette)||!io_.upload(io_.context,texture.source,pixels_,pixels))return fail("HQ TEXTURE WRITE");
        cursor_+=palette+pixels;io_.service(io_.context);
    }
    return draw(texture,width,height,x,y);
}
bool FtHqVideo::sprite_hq(const MsVideoPlan& plan,const MsSpriteStrip& strip,unsigned top,unsigned height,bool allow_pairs) {
    unsigned y0=strip.y+top,y1=y0+height,logical_top=hq_y(y0),logical_height=hq_y(y1)-logical_top,width=strip.width*2,stride=(width+3)&~3u;
    uint32_t key[50];unsigned key_bytes=sprite_key(plan,strip,top,height,key);
    key[0]|=((y0%7)<<16)|(palette_format_==15?1u<<24:0);key[1]|=logical_height<<16;
    FtTextureCache::Texture texture;
    if(ensure_texture(key,key_bytes,texture)){++cache_hits_;return draw(texture,width,logical_height,strip.x*2,logical_top);}
    uint32_t shape[6];unsigned shape_palette=0;
    bool pairs=allow_pairs&&pair_shape(plan,strip,top,height,shape,shape_palette);
    if(pairs){auto* m=pair_find(shape);
        if(m&&m->count){uint32_t g[6]={0x5049584c,m->token[0],m->token[1],0,0,0};
            if(textures_.find(g,sizeof g,texture)){++cache_hits_;return pair_draw(plan,*m,texture,shape_palette,width,logical_height,strip.x*2,logical_top);}
        }else if(!m){pair_candidate(shape,shape_palette);pairs=false;}
        else if(m->token[0]==palette_ids_[shape_palette])pairs=false;
    }
    colors_.reset();std::memset(pixels_,0,stride*logical_height);bool overflow=false;
    unsigned last_tile=~0u;const uint16_t* cell=nullptr;
    for(unsigned row=0;row<logical_height&&!overflow;++row) {
        unsigned y=logical_top+row,native_y=((y*2+1)*7)/30;
        if(native_y<y0)native_y=y0;
        if(native_y>=y1)native_y=y1-1;
        unsigned line=native_y-strip.y;uint32_t code=strip.rows[line];unsigned tile=code&0x1ffff,palette=strip.row_palettes[line];
        if(tile!=last_tile){cell=hq_.cell(0,tile);last_tile=tile;if(!cell)return fail(hq_.error());}
        unsigned native_row=(code>>17)&15,first=native_row*35/16,last=(native_row+1)*35/16;
        int offset=int(y)-hq_y(native_y);if(offset<0)offset=0;
        unsigned extent=hq_y(native_y+1)-hq_y(native_y),position=(unsigned(offset)*2+1)*(last-first)/(extent*2);
        if(position>=last-first)position=last-first-1;
        unsigned sy=(code&(1u<<22))?last-1-position:first+position;
        unsigned mask=ms_zoom_mask(strip.width),out=0;
        for(unsigned x=0;x<16&&!overflow;++x)if(mask&(1u<<x))for(unsigned half=0;half<2;++half) {
            unsigned sx=x*2+half;if(code&(1u<<21))sx=31-sx;
            uint16_t pair=cell[sy*32+sx];
            if(pairs&&!(((pair&0xf0)&&(pair&15))||((pair&0xf000)&&(pair&0xf00))))pair=0;
            uint32_t c=pairs?uint32_t(pair):color(plan,palette,pair);
            if(!colors_.index(c,pixels_[row*stride+out++])){overflow=true;break;}
        }
    }
    if(overflow) {
        if(pairs){std::memcpy(negative_keys_[negative_at_++%32],shape,sizeof shape);return sprite_hq(plan,strip,top,height,false);}
        if(height==1)return fail("HQ SPRITE COLORS");
        unsigned half=height/2;return sprite_hq(plan,strip,top,half)&&sprite_hq(plan,strip,top+half,height-half);
    }
    if(pairs){if(pair_put(plan,shape,shape_palette,width,logical_height,stride,strip.x*2,logical_top))return true;
        if(!ok_)return false;
        return sprite_hq(plan,strip,top,height,false);}
    return put(key,key_bytes,width,logical_height,stride,strip.x*2,logical_top,palette_format_);
}
bool FtHqVideo::fix_hq(const MsVideoPlan& plan,unsigned x,unsigned top,unsigned width,unsigned height) {
    unsigned y1=top+height,logical_top=hq_y(top),logical_height=hq_y(y1)-logical_top,logical_width=width*2,stride=logical_width;
    uint32_t key[50]{};unsigned key_bytes=fix_key(plan,x,top,height,key,width);
    key[0]|=(top%7)<<16;key[1]|=logical_height<<16;
    FtTextureCache::Texture texture;
    if(ensure_texture(key,key_bytes,texture)){++cache_hits_;return draw(texture,logical_width,logical_height,x*2,logical_top);}
    colors_.reset();std::memset(pixels_,0,stride*logical_height);bool overflow=false;
    for(unsigned row=0;row<logical_height&&!overflow;++row) {
        unsigned y=logical_top+row,native_y=((y*2+1)*7)/30;
        if(native_y<top)native_y=top;
        if(native_y>=y1)native_y=y1-1;
        const auto& fix=plan.fix[native_y];unsigned native_row=(native_y+16)&7,first=native_row*18/8,last=(native_row+1)*18/8;
        int offset=int(y)-hq_y(native_y);if(offset<0)offset=0;
        unsigned extent=hq_y(native_y+1)-hq_y(native_y),position=(unsigned(offset)*2+1)*(last-first)/(extent*2);
        if(position>=last-first)position=last-first-1;
        unsigned sy=first+position;
        for(unsigned col=0;col<width&&!overflow;col+=8) {
            unsigned code=fix.cells[(x+col)/8],palette=fix.palettes[code>>12];
            const uint16_t* cell=hq_.cell(fix.bios?2:1,code&4095);if(!cell)return fail(hq_.error());
            for(unsigned sx=0;sx<16;++sx)if(!colors_.index(color(plan,palette,cell[sy*16+sx]),pixels_[row*stride+col*2+sx])){overflow=true;break;}
        }
    }
    if(overflow) {
        if(height>1){unsigned half=height/2;return fix_hq(plan,x,top,width,half)&&fix_hq(plan,x,top+half,width,height-half);}
        if(width>8){unsigned half=width/2;return fix_hq(plan,x,top,half,height)&&fix_hq(plan,x+half,top,width-half,height);}
        return fail("HQ FIX COLORS");
    }
    return put(key,key_bytes,logical_width,logical_height,stride,x*2,logical_top);
}
bool FtHqVideo::backdrop_hq(const MsVideoPlan& plan) {
    // Непрозрачную подложку очищает сам FT. Полноэкранный P8 ради одного
    // цвета расходовал почти 786432 выборки текселей и палитры на кадр.
    // Для короткого растра CLEAR ограничивается точными выходными строками.
    // Длинный растр и прозрачная подложка сохраняют прежний bitmap-путь.
    struct Band {unsigned first,last;uint32_t color;} bands[8]{};
    unsigned count=0;bool clearable=clear_backdrop_;
    for(unsigned y=0;clearable&&y<768;++y){unsigned logical=(y*160)>>8,native=((logical*2+1)*7)/30;
        uint32_t c=plan.backdrop[native];
        if((c>>24)!=255){clearable=false;break;}
        if(!count||bands[count-1].color!=c){
            if(count==8){clearable=false;break;}
            bands[count++]={y,y+1,c};
        }else bands[count-1].last=y+1;
    }
    if(clearable){
        // Первый CLEAR уже находится в начале списка; меняется только цвет.
        dl_[0]=0x02000000u|(bands[0].color&0xffffff);
        dl_state_[2]=dl_[0];
        for(unsigned i=1;i<count;++i)if(bands[i].color!=bands[0].color){const auto& b=bands[i];
            emit(0x1b000000u|b.first);emit(0x1c400000u|(b.last-b.first));
            emit(0x02000000u|(b.color&0xffffff));emit(0x26000004u);
        }
        if(count>1){emit(0x1b000000);emit(0x1c400300);}
        return ok_;
    }
    uint32_t palette=write_bank_*0x100000,source=palette+1024;
    if(!backdrop_valid_[write_bank_]||std::memcmp(backdrop_old_[write_bank_],plan.backdrop,sizeof plan.backdrop)) {
        colors_.reset();std::memset(pixels_,0,480*4);
        for(unsigned y=0;y<480;++y){unsigned n=((y*2+1)*7)/30;if(!colors_.index(plan.backdrop[n],pixels_[y*4]))return fail("HQ BACKDROP COLORS");}
        if(!io_.upload(io_.context,palette,colors_.rgba,colors_.count*4)||!io_.upload(io_.context,source,pixels_,480*4))return fail("HQ BACKDROP WRITE");
        cursor_+=colors_.count*4+480*4;std::memcpy(backdrop_old_[write_bank_],plan.backdrop,sizeof plan.backdrop);backdrop_valid_[write_bank_]=true;
    }else ++cache_hits_;
    if(io_.resource)io_.resource(io_.context,palette,4096);
    emit(0x07000000u|(16u<<19)|(4u<<9)|480);emit(0x28000000);emit(0x29000009);
    matrix(0,0,160,0);emit(0x01000000|source);emit(0x2a000000|palette);emit(0x08000100);vertex_hq(16,0);
    return ok_;
}
bool FtHqVideo::object_program(unsigned start,int x_q4,int y_q4){
    if(!io_.present_scene||start==words_)return true;
    unsigned count=words_-start;auto* program=reinterpret_cast<uint32_t*>(pixels_);
    int min_x=32767,max_x=-32768,min_y=32767,max_y=-32768;
    for(unsigned i=0;i<count;++i)if((dl_[start+i]&0xc0000000u)==0x40000000u){
        uint32_t w=dl_[start+i];int x=int((w>>15)&32767),y=int(w&32767);
        if(x&16384)x-=32768;
        if(y&16384)y-=32768;
        if(x<min_x)min_x=x;
        if(x>max_x)max_x=x;
        if(y<min_y)min_y=y;
        if(y>max_y)max_y=y;
    }
    // VERTEX2F remains signed Q4 before VERTEX_TRANSLATE is applied. A wide
    // scrolling plane can cross +1024 relative to its first (offscreen) column.
    // Clamp its anchor so every stored vertex is representable without wrap.
    if(min_x<=max_x){
        if(x_q4<max_x-16383)x_q4=max_x-16383;
        if(x_q4>min_x+16384)x_q4=min_x+16384;
        if(y_q4<max_y-16383)y_q4=max_y-16383;
        if(y_q4>min_y+16384)y_q4=min_y+16384;
    }
    uint32_t key[6]={0x4752504d,count,2166136261u,0x9e3779b9u,0x85ebca6bu,0xc2b2ae35u};
    for(unsigned i=0;i<count;++i){uint32_t w=dl_[start+i];
        if((w&0xc0000000u)==0x40000000u){int x=int((w>>15)&32767),y=int(w&32767);if(x&16384)x-=32768;if(y&16384)y-=32768;
            w=0x40000000u|((uint32_t(x-x_q4)&32767)<<15)|(uint32_t(y-y_q4)&32767);}
        program[i]=w;key[2]=(key[2]^w)*16777619u;key[3]=(key[3]+w)*0x9e3779b1u;
        key[4]^=w+0x9e3779b9u+(key[4]<<6)+(key[4]>>2);key[5]=(key[5]^((w<<13)|(w>>19)))*0x85ebca6bu;
    }
    FtTextureCache::Texture texture;
    if(!textures_.find(key,sizeof key,texture)){
        if(!textures_.store(key,sizeof key,0,count*4,0,texture))return fail("OBJECT PROGRAM RAM_G");
        if(!io_.upload(io_.context,texture.source,program,count*4))return fail("OBJECT PROGRAM WRITE");
        cursor_+=count*4;
    }
    if(io_.resource)io_.resource(io_.context,texture.source,count*4);
    if(part_count_>=MS_PLAN_STRIPS+3)return fail("OBJECT PROGRAM COUNT");
    parts_[part_count_++]={texture.source,dl_+start,count,x_q4,y_q4};++program_count_;return true;
}
bool FtHqVideo::frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels){
    if(build_frame(plan,minimum_bright_pixels))return true;
    if(std::strcmp(error_,"RAM_G ATLAS COPY CAPACITY")&&std::strcmp(error_,"HQ RAM_G CAPACITY")&&std::strcmp(error_,"OBJECT PROGRAM RAM_G"))return false;
    // Discard only resources absent from both displayed generations. Current
    // and previous object programs/textures retain their RAM_G addresses.
    if(io_.fence&&!io_.fence(io_.context))return false;
    textures_.clear_bank(write_bank_);
    return build_frame(plan,minimum_bright_pixels);
}
bool FtHqVideo::build_frame(const MsVideoPlan& plan,unsigned minimum_bright_pixels) {
    ok_=true;error_="";words_=cursor_=0;presented_=false;minimum_bright_pixels_=minimum_bright_pixels;bright_pixels_=0;
    dl_state_valid_=0;
    part_count_=program_count_=0;++pair_epoch_;
    if(io_.frame_begin)io_.frame_begin(io_.context);
    if(plan.failed||plan.strip_count>MS_PLAN_STRIPS||plan.palette_count>MS_PLAN_PALETTES)return fail("INVALID HQ SNAPSHOT");
    if(!io_.wait_swap(io_.context))return fail("HQ SWAP WAIT");
    write_bank_=(bank_+1)%3;textures_.begin(write_bank_,4096);plan_=&plan;cache_hits_=copy_bytes_=0;
    for(unsigned p=0;p<plan.palette_count;++p)palette_ids_[p]=palette_key(plan.palettes[p]);
    unsigned count=0,visited=0,previous_owner=~0u,previous_kind=~0u,group=0,program_group=0;
    for(unsigned sprite=0;sprite<381;++sprite) {
        unsigned kind=unsigned(graphics_kind(sprite,plan.writers[sprite]));
        unsigned owner=plan.owners[sprite];
        if(owner<0x100000||owner>=0x110000||owner!=previous_owner||kind!=previous_kind)program_group=sprite;
        group=kind==unsigned(GraphicsKind::backgrounds)?sprite:program_group;
        previous_owner=owner;previous_kind=kind;
        unsigned guard=0;
        for(uint16_t at=plan.first[sprite];at!=MS_PLAN_NONE;at=plan.strips[at].next) {
            if(at>=plan.strip_count||++visited>plan.strip_count||++guard>plan.strip_count)return fail("HQ SPRITE CHAIN");
            const auto& strip=plan.strips[at];if(strip.x<312&&strip.x+strip.width>8){component_[count]=uint16_t(group);program_component_[count]=uint16_t(program_group);kind_[count]=uint8_t(kind);order_[count++]=at;}
        }
    }
    if(visited!=plan.strip_count)return fail("INCOMPLETE HQ PLAN");
    // Gather the entire image before starting I/O. A native atlas shared by
    // many columns is fetched once with its complete useful recipe mask.
    hq_.begin_component();
    for(unsigned i=0;i<count;++i){const auto& s=plan.strips[order_[i]];
        uint32_t key[50];unsigned n=sprite_key(plan,s,0,s.height,key);unsigned logical=hq_y(s.y+s.height)-hq_y(s.y);
        key[0]|=((unsigned(s.y)%7)<<16)|(palette_format_==15?1u<<24:0);key[1]|=logical<<16;
        FtTextureCache::Texture texture;if(textures_.find(key,n,texture)||pair_cached(plan,s,0,s.height))continue;
        for(unsigned y=0;y<s.height;++y)if(!hq_.require(0,s.rows[y]&0x1ffff,i))return fail(hq_.error());
    }
    for(unsigned top=0;top<224;top+=64)for(unsigned x=0;x<320;x+=64){unsigned height=224-top;if(height>64)height=64;
        uint32_t key[50];unsigned n=fix_key(plan,x,top,height,key);key[0]|=(top%7)<<16;key[1]|=(hq_y(top+height)-hq_y(top))<<16;
        FtTextureCache::Texture texture;if(textures_.find(key,n,texture))continue;
        for(unsigned y=top;y<top+height;++y)for(unsigned col=x/8;col<x/8+8;++col){const auto& f=plan.fix[y];if(!hq_.require(f.bios?2:1,f.cells[col]&4095,count+(top/64)*5+x/64))return fail(hq_.error());}
    }
    if(!hq_.prefetch())return fail(hq_.error());
    emit(0x02000000);emit(0x1b000000);emit(0x1c400300);emit(0x26000007);
    emit(0x04ffffff);emit(0x100000ff);emit(0x2000000f);emit(0x09000700);emit(0x0b000014);emit(0x05000000);emit(0x1f000001);
    if(!backdrop_hq(plan))return false;
    emit(0x28000000);emit(0x29000000);matrix(152,0,160,0);stride_=0;phase_x_=~0u;
    parts_[part_count_++]={0,dl_,words_,0,0};
    unsigned object_start=words_;int object_x=0,object_y=0;
    for(unsigned i=0;i<count&&ok_;++i) {
        hq_.advance(i);
        if(!i||program_component_[i]!=program_component_[i-1]){
            if(io_.category)io_.category(io_.context,kind_[i]);
            if(i&&!object_program(object_start,object_x,object_y))return false;
            object_start=words_;const auto& first=plan.strips[order_[i]];
            object_x=hq_vertex_x(first.x*2);object_y=hq_vertex(hq_y(first.y));stride_=0;phase_x_=~0u;
        }
        const auto& strip=plan.strips[order_[i]];if(!sprite_hq(plan,strip,0,strip.height))return false;
        if(io_.progress)io_.progress(io_.context,i+1,count+20);
        io_.service(io_.context);
    }
    if(count&&!object_program(object_start,object_x,object_y))return false;
    unsigned done=count;
    if(io_.category)io_.category(io_.context,unsigned(GraphicsKind::fonts));
    object_start=words_;stride_=0;phase_x_=~0u;
    for(unsigned top=0;top<224&&ok_;top+=64)for(unsigned x=0;x<320&&ok_;x+=64) {
        unsigned height=224-top;if(height>64)height=64;
        hq_.advance(count+(top/64)*5+x/64);
        if(!fix_hq(plan,x,top,64,height))return false;
        if(io_.progress)io_.progress(io_.context,++done,count+20);
        io_.service(io_.context);
    }
    if(!object_program(object_start,0,0))return false;
    unsigned end=words_;emit(0x21000000);emit(0);if(!ok_)return false;
    parts_[part_count_++]={0,dl_+end,1,0,0};
    if(!hq_.finish())return fail(hq_.error());
    if(io_.fence&&!io_.fence(io_.context))return fail("HQ SLOT1 FENCE");
    if(bright_pixels_<minimum_bright_pixels_){program_count_=0;return true;}
    if(io_.present_scene&&words_+2*program_count_+2<=2048){
        if(!io_.present_scene(io_.context,parts_,part_count_))return fail("SLOT1 OBJECT PRESENT");
        words_+=2*program_count_+2;
    }else {program_count_=0;if(!io_.present(io_.context,dl_,words_))return fail("HQ PRESENT");}
    textures_.submitted();bank_=write_bank_;presented_=true;return true;
}
}
