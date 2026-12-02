// SPDX-License-Identifier: MIT
// Эталон для MS_VIDEO_VERIFY: копия src/object_video.cpp сборки k21j (класс ObjectVideoRef); не обновлять.
#include "object_video_ref.h"
#include "object_canvas.h"
#include "hq_color.h"
#include <cstring>
// Замер стадий prepare() для эмулятора (idf.py -D MS_PREP_PROF=1, отдельная папка сборки): такты спрайтов,
// отсечения, сборки списка и прочего; game.cpp пишет их строкой «MS PREP» раз в окно.
#define PREP_MARK(name)
#define PREP_ADD(slot,since) ((void)0)
#define PREP_COUNT(slot,n) ((void)0)
namespace mslug {
namespace {
// A background column the game has already placed this far beyond a screen edge is queued ahead:
// it scrolls in within a few frames and its strip is then in RAM_G already.
constexpr int strip_lead=64;
void hint_strip(const ObjectSprite& s,const ObjectAssets& assets,const ObjectVideoIo& io){
    const int left=s.x,right=s.x+int(s.zoom_x)+1;
    if(left>=312+strip_lead||right<=8-strip_lead||s.rows>32)return;
    const auto* resource=assets.find(s.key);
    if(!resource)return;
    if(const auto* strip=io.strips->find(resource->first,resource->count))io.hint(io.context,strip->at,strip->pages*512u);
}
int min(int a,int b){return a<b?a:b;} int max(int a,int b){return a>b?a:b;}
// Native (NGPU) textures on the virtual 640x480 canvas, as in R-Type: FT
// draws 640x480, the board scales the frame to its 4:3 window. Exact Q8
// steps 122/120 cover 305x225 native pixels, centred: half a native column
// or line of backdrop on each side. Output pixel i samples native
// x = 8 + (122*i - 67)/256, y = (120*j - 68)/256.
constexpr int sample_x=122,sample_y=120,phase_x=67,phase_y=68;
static_assert(sample_x*canvas::width>=305*256-1&&sample_y*canvas::height==225*256);
constexpr int legacy_edge(int n,int step){return n>=0?(n+step-1)/step:n/step;}
constexpr int legacy_x(int x){return legacy_edge(256*(x-8)+phase_x,sample_x);}
constexpr int legacy_y(int y){return legacy_edge(256*y+phase_y,sample_y);}
// Edges of clipped spans are integers on the native grid. Store their
// exact FT sampling positions once, including the right and bottom edges.
struct SampleGrid {
    int16_t x[313]{}, y[225]{};
    constexpr SampleGrid() {
        for(int i=8;i<=312;++i)x[i]=int16_t(canvas::x(i));
        for(int i=0;i<=224;++i)y[i]=int16_t(canvas::y(i));
    }
};
constexpr SampleGrid grid{};
constexpr uint16_t masks[16]={0x0100,0x0110,0x1110,0x1114,0x5114,0x5154,0x5554,0x5555,0x5755,0x575d,0xd75d,0xd7dd,0xf7dd,0xf7df,0xffdf,0xffff};
// Отрезки подряд идущих исходных столбцов при горизонтальном сжатии zoom_x (masks): зависят
// только от него, поэтому считаются один раз при сборке, а не на каждый спрайт.
struct ColumnRuns {
    struct Run {uint8_t source,out,width;} runs[8]{};
    uint8_t count=0;
    constexpr explicit ColumnRuns(unsigned zoom){
        unsigned out=0;
        for(unsigned x=0;x<16;++x)if(masks[zoom]&(1u<<x)){
            if(count&&runs[count-1].source+runs[count-1].width==x)++runs[count-1].width;
            else runs[count++]={uint8_t(x),uint8_t(out),1};
            ++out;
        }
    }
};
constexpr ColumnRuns column_runs[16]={ColumnRuns(0),ColumnRuns(1),ColumnRuns(2),ColumnRuns(3),ColumnRuns(4),ColumnRuns(5),
    ColumnRuns(6),ColumnRuns(7),ColumnRuns(8),ColumnRuns(9),ColumnRuns(10),ColumnRuns(11),ColumnRuns(12),ColumnRuns(13),
    ColumnRuns(14),ColumnRuns(15)};
unsigned reverse16(unsigned bits){
    bits=((bits&0x5555u)<<1)|((bits>>1)&0x5555u);
    bits=((bits&0x3333u)<<2)|((bits>>2)&0x3333u);
    bits=((bits&0x0f0fu)<<4)|((bits>>4)&0x0f0fu);
    return ((bits&0xffu)<<8)|(bits>>8);
}
}
ObjectReady ObjectVideoRef::bank(const ObjectAssets::Range& range,ObjectVideoIo io,uint32_t& texture){
    const uint32_t sector=range.file>>9;
    auto& bank=banks_[(sector^(sector>>6)^(sector>>12))&(bank_slots-1)];
    PREP_COUNT(19,1);
    if(bank.file==range.file&&bank.bytes==range.bytes){texture=bank.texture;return bank.ready;}
    texture=no_address;
    PREP_MARK(t_src);
    const auto ready=io.source(io.context,range.file,range.bytes,&texture);
    PREP_ADD(18,t_src);PREP_COUNT(17,1);
    bank={range.file,texture,range.bytes,ready};
    return ready;
}
ObjectReady ObjectVideoRef::baked_palette(uint32_t offset,ObjectVideoIo io,uint32_t& address){
    const unsigned page=io.hq->palette_page,within=offset&(page-1);
    const auto ready=bank({io.hq->palette_at+offset-within,page,within},io,address);
    if(ready==ObjectReady::ready)address+=within;
    return ready;
}
bool ObjectVideoRef::palettes(const ObjectScene& scene,const uint8_t* ids,unsigned count,ObjectVideoIo io,uint32_t& out){
    if(!count||count>16)return fail("OBJECT PALETTE COUNT");
    unsigned hash=0;
    for(unsigned n=0;n<count;++n)hash=33*hash+ids[n];
    auto& saved=palette_refs_[(hash^(hash>>8))&15];
    if(saved.count==count&&!std::memcmp(saved.ids,ids,count)){out=saved.at;return true;}
    for(unsigned n=0;n<count;++n){
        std::memcpy(palette_+n*16,scene.colors+ids[n]*16,64);palette_[n*16]=0;}
    if(!io.palette(io.context,palette_,count*16,&out))return fail("OBJECT PALETTE UPLOAD");
    saved.at=out;saved.count=count;std::memcpy(saved.ids,ids,count);
    return true;
}
ObjectReady ObjectVideoRef::resolve_hq(const ObjectScene& scene,ObjectVideoIo io){
    // Evo reads aligned 16 KiB pages. Reserve a 32 KiB DMA only when the
    // visible cells need both pages, including a cell crossing their seam.
    // A hash collision conservatively joins the pages. Reuse idle DL scratch.
    constexpr unsigned page=ObjectHq::bank/2,buckets=1024,words=buckets/32;
    uint32_t* halves=program_;
    const bool split=io.hq->atlas.directory!=nullptr;
    for(unsigned i=0;i<fix_count_;++i){
        auto& f=fix_parts_[i];
        const unsigned at=io.hq->fix_objects.file+(f.part->tex&~32767u);
        const auto state=bank({at,32768,0},io,f.bank);
        if(state==ObjectReady::pending)pending_=true;
        else if(state!=ObjectReady::ready)return state;
        else if(f.bank>0x300000-32768){fail("FIX OBJECT RAM_G RANGE");return ObjectReady::failed;}
    }
    if(split)std::memset(halves,0,2*words*sizeof(*halves));
    for(unsigned i=0;split&&i<count_;++i){
        const auto& s=spans_[i];
        const unsigned file=s.hq_cell,bucket=file/ObjectHq::bank%buckets;
        const unsigned offset=file%ObjectHq::bank;
        const unsigned bytes=2*s.stride*s.texture_height();
        if(bytes>ObjectHq::bank-offset){fail("HQ TEXTURE BANK EXTENT");return ObjectReady::failed;}
        const uint32_t bit=1u<<(bucket%32);
        if(offset<page)halves[bucket/32]|=bit;
        if(offset+bytes>page)halves[words+bucket/32]|=bit;
    }
    for(unsigned i=0;i<count_;++i){
        auto& s=spans_[i];
        const uint32_t file=s.hq_cell;
        const unsigned bucket=file/ObjectHq::bank%buckets;
        const bool both=!split||(halves[bucket/32]&halves[words+bucket/32]&(1u<<(bucket%32)))!=0;
        const unsigned bytes=both?ObjectHq::bank:page,offset=file%bytes;
        uint32_t at=0;
        const auto state=bank({file-offset,bytes,offset},io,at);
        if(state==ObjectReady::pending){pending_=true;continue;}
        if(state==ObjectReady::capacity)return state;
        if(state!=ObjectReady::ready||at>0x300000-bytes){
            fail("HQ TEXTURE DMA");return ObjectReady::failed;
        }
        s.hq_cell=at+offset;
        s.source=s.hq_cell+(s.source-file);
        if(!s.hq_rows)s.hq_tile_slot=uint8_t(offset/(s.stride==16?1120:288));
    }
    if(!pending_&&!io.dependencies_only)return ObjectReady::ready;
    // Queue baked palettes alongside outstanding textures, including zoomed tiles.
    int16_t ids[256];for(auto& id:ids)id=-2;
    for(unsigned i=0;i<count_;++i){
        const auto& s=spans_[i];
        auto& id=ids[s.palette];
        if(id==-2)id=int16_t(io.hq->color_id(scene.colors+s.palette*16));
        const auto* v=io.hq->variant(s.hq_material,id);
        if(!v)continue;
        uint32_t at=0;
        const auto state=baked_palette(v->address(),io,at);
        if(state==ObjectReady::pending)pending_=true;
        else if(state!=ObjectReady::ready){fail("HQ ARGB8888 DMA");return state;}
    }
    return pending_?ObjectReady::pending:ObjectReady::ready;
}
const ObjectAssets::Source* ObjectVideoRef::column_source(const ObjectSprite& s,const ObjectAssets& assets){
    if(s.column>=381)return assets.find(s.key);
    auto& c=column_sources_[s.column];
    if(c.assets==&assets&&c.generation==assets.generation()&&!std::memcmp(c.key,s.key,sizeof c.key))return c.source;
    c.source=assets.find(s.key);std::memcpy(c.key,s.key,sizeof c.key);c.assets=&assets;c.generation=assets.generation();
    return c.source;
}
bool ObjectVideoRef::rect(uint32_t source,unsigned stride,uint32_t palette,int x,int y,int width,int height,int step,
                       const int* solid,bool mirror,const uint8_t* mask_rows,unsigned mask_x,bool solid_cross){
    int a=max(x,8),b=min(x+width,312),t=max(y,0),d=min(y+height,224);
    if(a>=b||t>=d)return true;
    if(count_==span_capacity){
        // A later draw cannot reveal a span hidden by the prefix already
        // collected. Reclaim space once before dropping the whole frame.
        if(!pressure_cull_){pressure_cull_=true;cull(false);}
        if(count_==span_capacity)return exceed("OBJECT SPAN CAPACITY");
    }
    const unsigned crop_x=mirror?x+width-b:a-x,crop_y=step==1?t-y:step==-1?y+height-d:0;
    source+=crop_x+crop_y*stride;
    auto& s=spans_[count_++];s.source=source;s.palette=palette;s.stride=uint16_t(stride);s.hq_cell=active_cell_;
    s.hq_width=s.hq_height=0;s.hq_rows=0;s.hq_edges=0;s.hq_material=active_material_;
    s.x=uint16_t(a);s.y=uint16_t(t);s.width=uint16_t(b-a);s.height=uint16_t(d-t);s.step=int8_t(step);s.opaque=solid!=nullptr;s.mirror=mirror;
    s.mask_rows=mask_rows?mask_rows+2*crop_y:nullptr;s.mask_x=uint8_t(mask_x+crop_x);s.solid_cross=solid_cross;
    if(solid)for(unsigned n=0;n<4;++n)s.solid[n]=int16_t(solid[n]);
    return true;
}
const ZoomColumnCatalog::Entry* ObjectVideoRef::find_column(const ObjectSprite& s,unsigned phase,const uint8_t* zoom,
                                                         const ZoomColumnCatalog& catalog,ZoomColumnRecipe& recipe){
    if(s.zoom_x==15&&s.zoom_y==255)return nullptr;
    return column_keys_.make(s,phase,zoom,recipe)?catalog.find(recipe.key):nullptr;
}
bool ObjectVideoRef::sprite(const ObjectSprite& s,const ObjectScene& scene,const ObjectAssets& assets,const uint8_t* zoom,ObjectVideoIo io){
    if(io.hq&&io.hq->column_count){
        const bool visible_x=s.x<312&&s.x+s.zoom_x+1>8;
        if(!visible_x&&unlimited_front_)return true;
        ZoomColumnRecipe recipe{};
        if(const auto* col=hq_column(s,scene.animation,zoom,*io.hq,recipe))return prepared_hq(s,io,*col,recipe);
    }
    if(io.hq&&(s.zoom_x!=15||s.zoom_y!=255))return zoomed_hq(s,scene,zoom,io);
    const unsigned source_height=16u*unsigned(min(s.rows,32));
    const bool on_screen_x=s.x<312&&s.x+s.zoom_x+1>8;
    if(!on_screen_x&&!s.kind&&io.hint&&io.strips&&!io.hq)hint_strip(s,assets,io);
    if(unlimited_front_&&!on_screen_x)return true;
    const int origin=int(s.y)-16;
    const bool on_screen_y=(origin<224&&origin+int(source_height)>0)||
                           (origin-512<224&&origin-512+int(source_height)>0);
    if(unlimited_front_&&!on_screen_y)return true;
    ZoomColumnRecipe recipe{};
    const auto* entry=!io.hq&&io.columns&&on_screen_x&&on_screen_y?
        find_column(s,scene.animation&7,zoom,*io.columns,recipe):nullptr;
    bool extra_rows=false;
    PREP_COUNT(29,io.dependencies_only?0:1);
    PREP_MARK(t_rows);
    if(!entry||!unlimited_front_){
        bool visible=false;
        if(unlimited_front_&&row_cached_&&s.y==row_y_&&s.rows==row_rows_&&s.zoom_y==row_zoom_){
            visible=row_visible_;extra_rows=row_extra_;PREP_COUNT(25,1);
        }else{
            runs_cached_=false;
            if(unlimited_front_&&s.zoom_y==255&&s.rows<=32&&identity_zoom_){
                // Identity rows are linear within each visible interval. Build the
                // exact runs directly; only the line-limited path needs a row map.
                PREP_COUNT(24,1);
                runs_cached_=true;row_run_count_=0;needed_rows_=0;
                for(int origin=int(s.y)-16-512,pass=0;pass<2;++pass,origin+=512){
                    const int top=max(0,origin),end=min(224,origin+int(source_height));
                    if(top>=end)continue;
                    visible=true;
                    row_runs_[row_run_count_++]={int16_t(top-origin),uint8_t(top),uint8_t(end-top),1};
                    const unsigned first=unsigned(top-origin)/16,last=unsigned(end-1-origin)/16;
                    needed_rows_|=(~0u>>(31-last))&(~0u<<first);
                }
            }else if(s.zoom_y==255&&s.rows<=32&&identity_zoom_){
                PREP_COUNT(22,1);
                std::memset(rows_,255,sizeof rows_);
                // The ordinary full-size object is one contiguous source interval,
                // possibly wrapped by the native 512-line coordinate space.
                for(int origin=int(s.y)-16,pass=0;pass<2;++pass,origin-=512){
                    int first=max(origin,0),end=min(origin+int(source_height),224);
                    for(int line=first;line<end;++line)if(++front_[line]<=96){rows_[line]=int16_t(line-origin);visible=true;}
                }
            }else for(unsigned line=(PREP_COUNT(23,1),0u);line<224;++line){
                unsigned sl=(line+16-s.y)&511;
                if(sl>=unsigned(min(s.rows,32))*16){rows_[line]=-1;continue;}
                if(!unlimited_front_&&++front_[line]>96){rows_[line]=-1;continue;}
                unsigned sy=zoom_column_sample(sl,s.rows,s.zoom_y,zoom);
                rows_[line]=int16_t(sy);visible=true;if(sy>=source_height)extra_rows=true;
            }
            if(unlimited_front_){row_cached_=true;row_y_=s.y;row_rows_=s.rows;row_zoom_=s.zoom_y;row_visible_=visible;row_extra_=extra_rows;}
        }
        PREP_ADD(26,t_rows);
        if(!visible||!on_screen_x)return true;
    }
    if(entry){
        const unsigned stride=s.zoom_x+1;
        if(entry->bytes()!=stride*source_height)return fail("OBJECT ZCOL GEOMETRY");
        ++column_matches_;
        if(entry->flags()&ZoomColumnCatalog::transparent)return true;
        ObjectAssets::Range range;
        if(!io.columns->range(*entry,range))return fail("OBJECT ZCOL BANK");
        diag_use(range.file+range.offset,entry->bytes(),s.kind==0);
        uint32_t texture=0;
        const auto ready=bank(range,io,texture);
        if(ready==ObjectReady::failed)return fail("OBJECT DMA FAILED");
        if(ready==ObjectReady::pending){
            pending_=true;
            if(!through_||texture==no_address){blocked_=true;return true;}
        }
        if(texture>=0x300000||range.bytes>0x300000-texture)return fail("OBJECT RAM_G RANGE");
        if(blocked_||(pending_&&!through_)||io.dependencies_only)return true;
        uint32_t palette=0;
        {PREP_MARK(t_pal);const bool got=palettes(scene,recipe.palettes,recipe.count,io,palette);PREP_ADD(12,t_pal);PREP_COUNT(13,1);if(!got)return false;}
        const uint8_t* mask_rows=io.opacity&&!(entry->flags()&ZoomColumnCatalog::opaque)?
            io.opacity(io.context,range.file+range.offset,stride,source_height):nullptr;
        auto draw_interval=[&](unsigned top,unsigned end,unsigned subline){
            const int solid[]={s.x,int(top),s.x+int(stride),int(end)};
            return rect(texture+range.offset+subline*stride,stride,palette,s.x,top,stride,end-top,1,
                        entry->flags()&ZoomColumnCatalog::opaque?solid:nullptr,false,
                        mask_rows?mask_rows+2*subline:nullptr);
        };
        if(unlimited_front_){
            // Baked rows already follow the LSPC shrink table. Without line
            // clipping the only discontinuity is the native 512-line wrap.
            for(int origin=int(s.y)-16-512,pass=0;pass<2;++pass,origin+=512){
                const int top=max(0,origin),end=min(224,origin+int(source_height));
                if(top<end&&!draw_interval(top,end,top-origin))return false;
            }
        }else for(unsigned at=0;at<224;){
            if(rows_[at]<0){++at;continue;}
            const unsigned subline=(at+16-s.y)&511;
            unsigned end=at+1;
            while(end<224&&rows_[end]>=0&&subline+end-at<source_height)++end;
            if(!draw_interval(at,end,subline))return false;
            at=end;
        }
        return true;
    }
    PREP_MARK(t_runs);
    if(!runs_cached_){
    runs_cached_=true;
    row_run_count_=0;needed_rows_=0;
    for(unsigned at=0;at<224;){
        const int source=rows_[at];
        if(source<0){++at;continue;}
        int step=1;unsigned end=at+1;
        if(end<224&&rows_[end]>=0&&rows_[end]-source>=-1&&rows_[end]-source<=1)step=rows_[end]-source;
        while(end<224&&rows_[end]>=0&&rows_[end]==source+step*int(end-at))++end;
        row_runs_[row_run_count_++]={int16_t(source),uint8_t(at),uint8_t(end-at),int8_t(step)};
        const unsigned first=unsigned(min(source,rows_[end-1]))>>4,last=unsigned(max(source,rows_[end-1]))>>4;
        for(unsigned row=first;row<=last;++row)needed_rows_|=1u<<row;
        at=end;
    }
    }
    PREP_ADD(27,t_runs);
    PREP_MARK(t_find);
    const auto* resource=extra_rows||io.hq?nullptr:column_source(s,assets);
    PREP_ADD(20,t_find);PREP_COUNT(21,1);
    if(!io.hq&&!resource&&!assets.universal())return fail("OBJECT SOURCE NOT PREPARED");
    if(!resource)++universal_;
    if(resource&&(resource->width!=16||resource->height!=source_height))return fail("OBJECT SOURCE GEOMETRY");
    const auto* runs=column_runs[s.zoom_x].runs;const unsigned run_count=column_runs[s.zoom_x].count;
    // Без каталога (универсальный источник) обходятся только ряды тайлов, видимые на экране.
    const unsigned parts=resource?resource->count:32;
    uint32_t rows_left=resource?0:needed_rows_;
    // A background source with a strip in the DAT: its parts lie one after another in the strip.
    const auto* strip=resource&&!s.kind&&io.strips&&!io.hq?io.strips->find(resource->first,resource->count):nullptr;
    unsigned strip_at=0;
    for(unsigned k=0;;++k){
        unsigned n=k;
        if(resource){if(k>=parts)break;}
        else{if(!rows_left)break;n=unsigned(__builtin_ctz(rows_left));rows_left&=rows_left-1;}
        ObjectAssets::Part p{};ObjectAssets::Range range{};unsigned palette_first=0,palette_count;uint8_t direct_palette=0;bool mirror=false,reflect_y=false;
        bool solid_cross=false;
        uint32_t piece=0;   // the part's own DAT offset (opacity masks, records), wherever it is loaded from
        if(resource){p=assets.part(resource->first+n);palette_first=p.palette*16;palette_count=min(16,int(s.palette_count)-int(palette_first));
            const unsigned part_at=strip_at;strip_at+=p.bytes;
            if(!(p.phases&(1u<<(scene.animation&7))))continue;
            if(strip){
                if(strip_at>strip->pages*512u)return fail("OBJECT STRIP SIZE");
                range={strip->at,strip->pages*512u,part_at};piece=assets.base()+p.offset;
            }else{
                if(!assets.range(p.offset,p.bytes,range))return fail("OBJECT RESOURCE BANK");
                piece=range.file+range.offset;
            }
        }else{
            // Any native animation/map combination can address the complete
            // offline ROM bank. Only descriptors are interpreted on the ESP;
            // the prepared indexed texture still arrives via Evo DMA.
            unsigned word=s.tiles[n],attr=word>>16,code=((word&65535)|((attr<<12)&0xf0000))&0x1ffff;
            if(attr&8)code=(code&~7u)|(scene.animation&7);else if(attr&4)code=(code&~3u)|(scene.animation&3);
            active_cell_=0;
            if(io.hq){
                const unsigned flags=io.hq->flags(0,code);
                if(!flags)continue;
                solid_cross=(flags&2)!=0;
                const uint32_t addr=io.hq->sprite_address(code);
                range={addr&~(ObjectHq::bank-1),ObjectHq::bank,addr%ObjectHq::bank};
                active_material_=io.hq->material(0,code);
                if(flags&4)p.opaque=(1u<<30)|(15u<<15)|(15u<<20);
            }else{
                bool nonempty;if(!assets.tile(code,range,nonempty))return fail("OBJECT UNIVERSAL BANK");if(!nonempty)continue;
            }
            mirror=attr&1;reflect_y=attr&2;
            p.bounds=(n*16<<5)|(15u<<15)|(15u<<20);p.phases=255;direct_palette=uint8_t(attr>>8);palette_count=1;
        }
        if(resource&&palette_first>=s.palette_count)return fail("OBJECT SOURCE PALETTES");
        uint32_t texture=0,palette=0;
        bool resolved=false,waiting=false;
        const uint8_t* mask_rows=nullptr;
        int bx=p.x(),by=p.y(),bw=p.width(),bh=p.height();
        for(unsigned r=0;r<run_count&&!waiting;++r){const auto& run=runs[r];int a=max(run.source,bx),b=min(run.source+run.width,bx+bw);if(a>=b)continue;
            const int x=s.x+run.out+a-run.source;
            if(x>=312||x+b-a<=8)continue;
            for(unsigned i=0;i<row_run_count_;++i){
                const auto& row=row_runs_[i];
                const int sy=row.source,step=row.step;int t=0,d=row.height;
                const unsigned target=row.top;
                if(step==1){t=max(0,by-sy);d=min(d,by+bh-sy);}
                else if(step==-1){t=max(0,sy-(by+bh-1));d=min(d,sy-by+1);}
                else if(sy<by||sy>=by+bh)continue;
                if(t>=d)continue;
                if(!resolved){
                    if(io.hq){
                        active_cell_=texture=range.file+range.offset;
                        palette=direct_palette;
                    }else{
                        const auto ready=bank(range,io,texture);
                        diag_use(resource?piece:range.file+range.offset,resource?p.bytes:256u,s.kind==0);   // кусок реально виден в кадре
                        if(ready==ObjectReady::failed)return fail("OBJECT DMA FAILED");
                        if(ready==ObjectReady::pending){
                            pending_=true;
                            if(!through_||texture==no_address){blocked_=waiting=true;break;}
                        }
                        if(texture>=0x300000||range.bytes>0x300000-texture)return fail("OBJECT RAM_G RANGE");
                        if(blocked_||(pending_&&!through_)||io.dependencies_only){waiting=true;break;}
                        texture+=range.offset;
                        {PREP_MARK(t_pal);const bool got=palettes(scene,resource?s.palettes+palette_first:&direct_palette,palette_count,io,palette);PREP_ADD(12,t_pal);PREP_COUNT(13,1);if(!got)return false;}
                        if(io.opacity&&bw<=16){PREP_MARK(t_op);mask_rows=io.opacity(io.context,resource?piece:range.file+range.offset,bw,bh);PREP_ADD(14,t_op);PREP_COUNT(15,1);}
                    }
                    resolved=true;
                }
                int first=sy+step*t,low=step==-1?first-(d-t-1):first;
                int source_y=reflect_y?bh-(low-by)-(step?d-t:1):low-by;
                uint32_t source=texture+source_y*bw+(mirror?bw-(b-bx):a-bx);int solid[4];const int* opaque=nullptr;
                if(p.solid()){
                    int ox=p.solid_x(),oy=p.solid_y(),ow=p.solid_width(),oh=p.solid_height();
                    int sl=max(a,bx+ox),sr=min(b,bx+ox+ow),st=t,sd=d;
                    if(step==1){st=max(t,by+oy-sy);sd=min(d,by+oy+oh-sy);}
                    else if(step==-1){st=max(t,sy-(by+oy+oh-1));sd=min(d,sy-(by+oy)+1);}
                    else if(sy<by+oy||sy>=by+oy+oh)sd=st;
                    if(sl<sr&&st<sd){solid[0]=s.x+run.out+sl-run.source;solid[1]=target+st;
                        solid[2]=s.x+run.out+sr-run.source;solid[3]=target+sd;opaque=solid;}
                }
                if(!rect(source,bw,palette,x,target+t,b-a,d-t,reflect_y?-step:step,opaque,mirror,
                         mask_rows?mask_rows+2*source_y:nullptr,mirror?bw-(b-bx):a-bx,solid_cross))return false;
            }
        }
    }
    return true;
}
bool ObjectVideoRef::prepared_hq(const ObjectSprite& s,ObjectVideoIo io,
                              const ObjectHq::Column& column,const ZoomColumnRecipe& recipe){
    const int width=s.zoom_x+1,height=min(s.rows,32)*16;
    const bool visible_x=s.x<312&&s.x+int(width)>8;
    for(int origin=int(s.y)-16-512,pass=0;pass<2;++pass,origin+=512){
        const int top=max(0,origin),bottom=min(224,origin+height);
        if(top>=bottom)continue;
        if(!unlimited_front_)for(int y=top;y<bottom;++y)++front_[y];
        if(!visible_x)continue;
        for(unsigned p=0;p<column.count;++p){
            const auto& strip=io.hq->strips[column.first+p];
            const int first=max(top,origin+strip.top),end=min(bottom,origin+strip.top+strip.lines);
            if(first>=end)continue;
            int y=first;
            while(y<end){
                while(y<end&&!unlimited_front_&&front_[y]>96)++y;
                if(y==end)break;
                const int start=y++;
                while(y<end&&(unlimited_front_||front_[y]<=96))++y;
                const unsigned rows=(strip.top+strip.lines)*35/16-strip.top*35/16;
                if(strip.palette>=recipe.count||strip.width!=width*2)return fail("HQ STRIP GEOMETRY");
                if(s.x+(strip.edges>>4)>=312||s.x+int(width)-(strip.edges&15)<=8)continue;
                const uint32_t file=io.hq->strip_at+strip.offset;
                active_cell_=file;
                active_material_=strip.material;
                const unsigned palette=recipe.palettes[strip.palette];
                const int bounds[]={s.x,start,s.x+int(width),y};
                if(!rect(file+(start-origin-strip.top)*width,width,palette,s.x,start,width,y-start,1,
                         strip.flags&4?bounds:nullptr))return false;
                auto& span=spans_[count_-1];
                span.hq_rows=uint16_t(rows);span.hq_height=uint8_t(strip.top%16);
                span.hq_edges=strip.edges;
            }
        }
    }
    return true;
}
bool ObjectVideoRef::zoomed_hq(const ObjectSprite& s,const ObjectScene& scene,const uint8_t* zoom,ObjectVideoIo io){
    const int left=max(8,s.x),right=min(312,s.x+s.zoom_x+1);
    if(left>=right&&unlimited_front_)return true;
    const unsigned height=min(s.rows,32)*16;
    int16_t lines[224];
    for(int y=0;y<224;++y){
        lines[y]=-1;
        const unsigned line=(y+16-s.y)&511;
        if(line>=height)continue;
        if(!unlimited_front_&&++front_[y]>96)continue;
        lines[y]=int16_t(zoom_column_sample(line,s.rows,s.zoom_y,zoom));
    }
    if(left>=right)return true;
    int u0=16,u1=0,screen=s.x;
    for(int u=0;u<16;++u)if(masks[s.zoom_x]&(1u<<u)){
        if(screen>=left&&screen<right){u0=min(u0,u);u1=u+1;}
        ++screen;
    }
    // Preserve the LSPC tile sequence, scanline limit, clipping and turnarounds.
    // Fit the surviving native sample window with one FT matrix per tile run.
    for(int y=0;y<224;){
        if(lines[y]<0){++y;continue;}
        const int first=lines[y],tile=first/16;
        int end=y+1,direction=0;
        for(;end<224&&lines[end]>=0&&lines[end]/16==tile;++end){
            const int delta=lines[end]-lines[end-1],sign=(delta>0)-(delta<0);
            if(sign&&direction&&sign!=direction)break;
            if(sign)direction=sign;
        }
        const int last=lines[end-1];
        const unsigned word=s.tiles[tile],attr=word>>16;
        unsigned id=((word&65535)|((attr<<12)&0xf0000))&0x1ffff;
        if(attr&8)id=(id&~7u)|(scene.animation&7);else if(attr&4)id=(id&~3u)|(scene.animation&3);
        const unsigned flags=io.hq->flags(0,id);
        if(flags){
            const uint32_t at=io.hq->sprite_address(id);
            active_cell_=at;
            active_material_=io.hq->material(0,id);
            const unsigned palette=attr>>8;
            const bool mx=attr&1,my=attr&2;
            const int vr=min(first&15,last&15),vh=max(first&15,last&15)-vr+1;
            const unsigned offset=(my?16-vr-vh:vr)*16+(mx?16-u1:u0);
            const int solid[]={left,y,right,end};
            const int step=(direction<0)!=my?-1:1;
            if(!rect(at+offset,16,palette,left,y,right-left,end-y,step,flags&4?solid:nullptr,mx))return false;
            spans_[count_-1].hq_width=uint8_t(u1-u0);
            spans_[count_-1].hq_height=uint8_t(vh);
        }
        y=end;
    }
    return true;
}
void ObjectVideoRef::cull(bool trim_edges){
    std::memset(cover_,0,sizeof cover_);
    const bool use_opacity=count_>=96;
    for(unsigned i=count_;i-->0;){auto& s=spans_[i];int x=s.x,y=s.y,w=s.width,h=s.height,t=y,d=y+h;
        const bool masked=use_opacity&&s.mask_rows;
        auto mask=[](unsigned word,int left,int right){int l=max(left-int(word*32),0),r=min(right-int(word*32),32);
            return l>=r?0u:(r==32?~0u:(1u<<r)-1)&~(l?((1u<<l)-1):0u);};
        unsigned first=unsigned(x)/32,last=unsigned(x+w-1)/32;
        const unsigned shift=unsigned(x)&31;
        const uint32_t first_mask=mask(first,x,x+w),last_mask=mask(last,x,x+w);
        auto sample=[&](int row){
            const unsigned line=s.step==1?row-y:s.step==-1?y+h-1-row:0;
            const auto* p=s.mask_rows+2*line;
            unsigned bits=(unsigned(p[0])|unsigned(p[1])<<8)>>s.mask_x;
            bits&=(1u<<w)-1;
            return s.mirror?reverse16(bits)>>(16-w):bits;
        };
        auto hidden=[&](unsigned row){
            if(masked){
                const uint32_t bits=sample(row);
                if((bits<<shift)&~cover_[row][first])return false;
                return first==last||!((bits>>(32-shift))&~cover_[row][last]);
            }
            const auto* covered=cover_[row];
            if((covered[first]&first_mask)!=first_mask)return false;
            if(first==last)return true;
            if((covered[last]&last_mask)!=last_mask)return false;
            for(unsigned b=first+1;b<last;++b)if(covered[b]!=~0u)return false;
            return true;
        };
        while(t<d&&hidden(t))++t;
        if(t==d){s.height=0;++culled_;continue;}
        if(trim_edges&&!s.hq_width){
            while(d>t&&hidden(d-1))--d;
            int a=x,b=x+w;uint32_t all[10];
            for(unsigned k=first;k<=last;++k){
                uint32_t covered_in_every_row=cover_[t][k];
                for(int row=t+1;row<d&&covered_in_every_row;++row)covered_in_every_row&=cover_[row][k];
                all[k]=covered_in_every_row;
            }
            auto covered=[&](int col){return (all[col/32]>>(col&31))&1;};
            while(a<b&&covered(a))++a;
            while(b>a&&covered(b-1))--b;
            const unsigned crop_x=s.mirror?x+w-b:a-x,crop_y=s.step==1?t-y:s.step==-1?y+h-d:0;
            s.source+=crop_x+crop_y*s.stride;
            s.x=uint16_t(a);s.y=uint16_t(t);s.width=uint16_t(b-a);s.height=uint16_t(d-t);
            // Mark only what survived the trim. Removed samples were
            // transparent or covered by a later draw already in cover_.
            if(s.mask_rows){
                s.mask_rows+=2*crop_y;s.mask_x+=uint8_t(crop_x);
                x=a;y=t;w=b-a;h=d-t;
            }
        }
        if(masked){
            const unsigned left=unsigned(x)/32,right=unsigned(x+w-1)/32,phase=unsigned(x)&31;
            for(int row=y;row<y+h;++row){
                const uint32_t bits=sample(row);
                cover_[row][left]|=bits<<phase;
                if(left!=right)cover_[row][right]|=bits>>(32-phase);
            }
            continue;
        }
        if(s.opaque){int sl=max(8,s.solid[0]),st=max(0,s.solid[1]),sr=min(312,s.solid[2]),sd=min(224,s.solid[3]);
            if(sl<sr&&st<sd){
                const unsigned left=unsigned(sl)/32,right=unsigned(sr-1)/32;
                const uint32_t head=mask(left,sl,sr),tail=mask(right,sl,sr);
                for(int row=st;row<sd;++row){
                    cover_[row][left]|=head;
                    if(left!=right){
                        cover_[row][right]|=tail;
                        for(unsigned k=left+1;k<right;++k)cover_[row][k]=~0u;
                    }
                }
            }
        }
    }
    unsigned out=0;
    while(out<count_&&spans_[out].height)++out;
    for(unsigned n=out+1;n<count_;++n)if(spans_[n].height)spans_[out++]=spans_[n];
    count_=out;
}
void ObjectVideoRef::match_fix(const ObjectScene& scene,const FixObjects& catalog,uint64_t (&covered)[28]){
    for(unsigned i=0;i<catalog.count;++i){
        const auto& item=*catalog.items[i];
        if(item.parts>FixObjects::max_visible_parts-fix_count_||!item.matches(scene))continue;
        const uint64_t mask=((uint64_t(1)<<item.w)-1)<<item.x;
        bool busy=false;
        for(unsigned y=item.y;y<item.y+item.h;++y)busy|=(covered[y]&mask)!=0;
        if(busy)continue;
        for(unsigned y=item.y;y<item.y+item.h;++y)covered[y]|=mask;
        for(unsigned j=0;j<item.parts;++j)fix_parts_[fix_count_++]={item.images()+j,0};
    }
}
ObjectReady ObjectVideoRef::prepare(const ObjectScene& scene,const ObjectAssets& assets,const uint8_t* zoom,ObjectVideoIo io,uint32_t hud){
    if(diag_table_)std::memset(diag_keys_,0,sizeof diag_keys_);
    diag_parts_=diag_bytes_=0;
    through_=io.build_while_loading&&!io.hq&&!io.dependencies_only;blocked_=false;
    count_=words_=culled_=pixels_=universal_=column_matches_=program_words_=0;error_="";pending_=over_capacity_=pressure_cull_=false;background_=scene.colors[4095]&0xffffff;
    if(!zoom||!io.source||!io.palette||scene.count>381||scene.bios_font>1||(hud&3)||hud>0x300000-320*224||
       (io.palette_format!=15&&io.palette_format!=16)||(io.hq&&io.palette_format!=16)){fail("OBJECT VIDEO STATE");return ObjectReady::failed;}
    // Keep the extra metadata lookup and pixel-accurate tests on dense frames.
    if(scene.count<96)io.opacity=nullptr;
    format_=io.palette_format;
    active_cell_=0;
    for(auto& bank:banks_)bank.bytes=0;
    for(auto& palette:palette_refs_)palette.count=0;
    identity_zoom_=true;for(unsigned n=0;n<256;++n)if(zoom[255*256+n]!=n){identity_zoom_=false;break;}
    // Most scenes cannot reach the LSPC's 96-sprite line limit. Prove it
    // once from vertical intervals (including hidden X positions and 512
    // wrap), then share a row map across columns of the same native object.
    unlimited_front_=scene.count<=96;row_cached_=false;
    if(!unlimited_front_){int16_t events[225]{};
        for(unsigned n=0;n<scene.count;++n){const auto& s=scene.sprites[n];int height=min(s.rows,32)*16;
            for(int origin=int(s.y)-16,pass=0;pass<2;++pass,origin-=512){int first=max(origin,0),end=min(origin+height,224);
                if(first<end){++events[first];--events[end];}}}
        int active=0;unlimited_front_=true;
        for(unsigned row=0;row<224;++row){active+=events[row];if(active>96){unlimited_front_=false;break;}}
    }
    if(!unlimited_front_)std::memset(front_,0,sizeof front_);
    PREP_COUNT(io.dependencies_only?9:10,1);
    PREP_COUNT(28,!io.dependencies_only&&!unlimited_front_?1:0);
    PREP_MARK(t_sprites);
    // Полная подготовка запоминает свои столбцы; заказ банков следующего снимка пропускает неизменённые
    // (только при снимке без предела 96 спрайтов на строку: там пропуск сбил бы счёт спрайтов по строкам).
    // Только подготовка без предела по строкам: с ним часть строк спрайта отброшена, и её куски не заказаны.
    const bool remember=!io.dependencies_only&&!io.hq&&unlimited_front_;
    if(!io.dependencies_only)seen_epoch_=0;   // до успешного конца этой подготовки старым записям не верим
    const bool skip=io.skip_unchanged&&io.dependencies_only&&!io.hq&&unlimited_front_&&seen_epoch_;
    const unsigned phase=scene.animation&7;
    if(remember&&!++seen_next_)++seen_next_;
    auto fingerprint=[](const ObjectSprite& s){return s.key[0]^s.key[1]^s.key[2]^s.key[3];};
    auto inside_x=[](int x,unsigned zoom_x){return x>=8&&x+int(zoom_x)+1<=312;};
    for(unsigned n=0;n<scene.count;++n){const auto& s=scene.sprites[n];
        if(s.zoom_x>15||!s.rows||s.rows>63||s.palette_count>32){fail("OBJECT SPRITE STATE");return ObjectReady::failed;}
        if(skip&&s.column<381){
            const auto& seen=seen_[s.column];
            if(seen.epoch==seen_epoch_&&seen.fingerprint==fingerprint(s)&&seen.y==s.y&&seen.rows==s.rows&&
               seen.zoom_x==s.zoom_x&&seen.zoom_y==s.zoom_y&&seen.phase==phase&&
               (seen.x==s.x||(inside_x(seen.x,seen.zoom_x)&&inside_x(s.x,s.zoom_x)))){PREP_COUNT(30,1);continue;}
        }
        if(!sprite(s,scene,assets,zoom,io))return over_capacity_?ObjectReady::capacity:ObjectReady::failed;
        if(remember&&s.column<381)
            seen_[s.column]={seen_next_,fingerprint(s),s.x,s.y,s.rows,s.zoom_x,s.zoom_y,uint8_t(phase)};
    }
    PREP_ADD(io.dependencies_only?1:0,t_sprites);
    if(io.hq){
        fix_count_=0;
        uint64_t covered[28]{};
        match_fix(scene,io.hq->fix_objects,covered);
        const unsigned set=1+scene.bios_font;
        for(unsigned y=0;y<28;++y)for(unsigned x=1;x<39;++x){
            if(fix_count_&&(covered[y]&(uint64_t(1)<<x)))continue;
            unsigned cell=scene.fix[x*28+y],glyph=cell&4095,flags=io.hq->flags(set,glyph);
            if(!flags)continue;
            const uint32_t texture=io.hq->file(set,glyph)+ObjectHq::offset(set,glyph);
            active_cell_=texture;
            active_material_=io.hq->material(set,glyph);
            const unsigned palette=cell>>12;
            int bounds[]={int(x*8),int(y*8),int(x*8+8),int(y*8+8)};
            if(!rect(texture,8,palette,x*8,y*8,8,8,1,flags&4?bounds:nullptr))return ObjectReady::capacity;
        }
        cull(true);
        clip_hq();
        const auto resources=resolve_hq(scene,io);
        if(resources!=ObjectReady::ready||io.dependencies_only)return resources;
        const bool ordered=count_>=48;
        if(ordered)order_hq();
        if(build_hq(scene,io,ordered))return pending_?ObjectReady::pending:ObjectReady::ready;
        if(!over_capacity_)return ObjectReady::failed;
        if(!std::strcmp(error_,"HQ DISPLAY LIST CAPACITY")){
            bool split=false;
            for(unsigned i=0;i<count_;++i){
                split|=spans_[i].has_split;
                spans_[i].has_split=false;
            }
            if(split){
                over_capacity_=false;error_="";
                if(build_hq(scene,io,ordered))return pending_?ObjectReady::pending:ObjectReady::ready;
                if(!over_capacity_||std::strcmp(error_,"HQ DISPLAY LIST CAPACITY"))
                    return over_capacity_?ObjectReady::capacity:ObjectReady::failed;
            }
            // A narrow bitmap can require more state changes than its full
            // strip. Keep the original command budget on a crowded frame.
            bool cropped=false;
            for(unsigned i=0;i<count_;++i){
                auto& s=spans_[i];
                if(s.hq_edges||s.clip.left||s.clip.right||s.clip.top||s.clip.bottom){
                    s.hq_edges=0;s.clip={};cropped=true;
                }
            }
            if(cropped){
                over_capacity_=false;error_="";
                if(build_hq(scene,io,ordered))return pending_?ObjectReady::pending:ObjectReady::ready;
                if(!over_capacity_)return ObjectReady::failed;
            }
        }
        if(ordered){over_capacity_=false;error_="";}
        if(!ordered||!build_hq(scene,io)){
            if(!over_capacity_||std::strcmp(error_,"HQ DISPLAY LIST CAPACITY"))return over_capacity_?ObjectReady::capacity:ObjectReady::failed;
            // Group equal FT state only across disjoint rectangles. Keep the
            // original painter order for every pair sharing an output pixel.
            for(unsigned i=1;i<count_;++i){
                const auto span=spans_[i];
                auto key=[](const Span& s){
                    return (uint64_t(s.stride)<<48)|(uint64_t(s.hq_rows)<<32)|
                        (uint64_t(s.width)<<16)|s.height;
                };
                unsigned j=i;
                while(j){
                    const auto& prev=spans_[j-1];
                    if(key(prev)<=key(span)||(span.x<prev.x+prev.width&&prev.x<span.x+span.width&&
                        span.y<prev.y+prev.height&&prev.y<span.y+span.height))break;
                    spans_[j]=prev;--j;
                }
                spans_[j]=span;
            }
            over_capacity_=false;error_="";
            if(!build_hq(scene,io))return over_capacity_?ObjectReady::capacity:ObjectReady::failed;
        }
        return pending_?ObjectReady::pending:ObjectReady::ready;
    }
    if(pending_&&(!through_||blocked_)){if(remember&&!blocked_)seen_epoch_=seen_next_;return ObjectReady::pending;}
    if(io.dependencies_only)return ObjectReady::ready;
    PREP_MARK(t_hud);
    uint8_t ids[16];for(unsigned n=0;n<16;++n)ids[n]=uint8_t(n);uint32_t palette;
    if(!palettes(scene,ids,16,io,palette))return ObjectReady::failed;
    if(!hud_valid_||hud_bios_!=(scene.bios_font!=0)||std::memcmp(hud_fix_,scene.fix,sizeof hud_fix_)){
        hud_range_count_=0;
        for(unsigned y=0;y<28;++y){int left=-1,last=-1;
            auto keep=[&](){if(left>=0)hud_ranges_[hud_range_count_++]={uint8_t(left),uint8_t(last+1),uint8_t(y)};};
            // Empty gaps of four glyphs are separate GPU rectangles: no
            // texture/palette fetches across the transparent middle of HUD.
            // Offscreen native columns 0/39 never extend a visible rectangle.
            for(unsigned x=1;x<39;++x)if(!assets.font_empty(scene.bios_font,scene.fix[x*28+y]&4095)){
                if(left<0)left=int(x);
                else if(int(x)-last-1>=4){keep();left=int(x);}
                last=int(x);
            }
            keep();
        }
        std::memcpy(hud_fix_,scene.fix,sizeof hud_fix_);hud_bios_=scene.bios_font;hud_valid_=true;
    }
    for(unsigned n=0;n<hud_range_count_;++n){const auto& r=hud_ranges_[n];
        if(!rect(hud+r.row*8*320+r.left*8,320,palette,r.left*8,r.row*8,(r.right-r.left)*8,8,1))return ObjectReady::capacity;}
    PREP_ADD(4,t_hud);
    PREP_COUNT(6,count_);
    if(verify_spans){
        verify_count=count_;verify_pressure=pressure_cull_;
        for(unsigned n=0;n<count_;++n){const auto& s=spans_[n];
            verify_spans[n]={s.source,s.palette,s.stride,s.x,s.y,s.width,s.height,s.step,s.mirror};}
    }
    {PREP_MARK(t_cull);cull(true);PREP_ADD(2,t_cull);}
    PREP_COUNT(7,count_);PREP_COUNT(5,1);PREP_COUNT(8,scene.count);
    PREP_MARK(t_build);
    if(!build()){
        if(!over_capacity_)return ObjectReady::failed;
        over_capacity_=false;error_="";
        if(!build(true))return over_capacity_?ObjectReady::capacity:ObjectReady::failed;
    }
    PREP_ADD(3,t_build);
    if(remember)seen_epoch_=seen_next_;
    return pending_?ObjectReady::pending:ObjectReady::ready;   // pending here: built(), banks still loading
}
bool ObjectVideoRef::draw(FtCommands& commands){
    if(*error_||pending_||!program_words_)return false;
    if(!commands.words(program_,program_words_)||!commands.swap())return fail("OBJECT GPU SUBMIT");
    return true;
}
const uint32_t* ObjectVideoRef::hq_display_list(unsigned& bytes){
    bytes=0;
    if(*error_||pending_||!program_words_||program_[0]!=FtCommands::dlstart_code||program_words_+2>dl_capacity)return nullptr;
    // Match the existing FIFO swap epilogue exactly, excluding CMD_DLSTART.
    program_[program_words_]=0x2b000000;
    program_[program_words_+1]=0x2c000000;
    program_[program_words_+2]=0;
    bytes=4*(program_words_+2);
    return program_+1;
}
unsigned ObjectVideoRef::hq_phase(unsigned phase,int step,unsigned length,uint32_t previous){
    previous&=0xffffff;
    if(previous==phase)return phase;
    const unsigned fraction=phase&255,increment=unsigned(step)&255;
    const unsigned key=(length<<16)|(increment<<8)|fraction;
    auto& memo=hq_work_.phases[(key^(key>>6)^(key>>12)^(key>>18))&63];
    if(memo.key!=key){
        // All output vertices are integer-aligned and use nearest sampling.
        // Find the interval of offsets that selects the exact same texel at
        // every position. Fractions repeat after 256/gcd(step,256) samples.
        const unsigned divisor=increment?increment&-increment:256;
        unsigned lo=fraction,hi=fraction;
        if(length>=256/divisor){
            lo=fraction&(divisor-1);hi=256-divisor+lo;
        }else{
            unsigned value=fraction;
            for(unsigned i=1;i<length;++i){
                value=(value+increment)&255;
                if(value<lo)lo=value;
                if(value>hi)hi=value;
            }
        }
        memo={key,uint8_t(lo),uint8_t(255-hi)};
    }
    const unsigned lo=phase-memo.low,hi=phase+memo.high;
    if(previous>=lo&&previous<=hi)return previous;
    const unsigned center=(phase&~255u)+128;
    return center<lo?lo:center>hi?hi:center;
}
int ObjectVideoRef::Span::vertical_transform(unsigned output_height,int& origin)const{
    const int v=(source-hq_cell)/stride,th=texture_height();
    const int v0=hq_rows?(v+hq_height)*35/16-hq_height*35/16:v*th/stride;
    const int v1=hq_rows?(v+height+hq_height)*35/16-hq_height*35/16:
        (v+(hq_height?hq_height:step?height:1))*th/stride;
    const int dy=step?((v1-v0)*256+int(output_height)/2)/int(output_height):0;
    origin=step<0?v1*256-1-dy/2:step?v0*256+dy/2:(v0+v1)*128;
    return step<0?-dy:dy;
}
void ObjectVideoRef::clip_hq(){
    unsigned occluders=0;
    for(unsigned i=0;i<count_;++i){
        auto& s=spans_[i];s.clip={};
        s.solid_cross=s.solid_cross&&s.width==16&&s.height==16&&s.step!=0&&s.source==s.hq_cell;
        occluders+=s.solid_cross||s.opaque;
    }
    if(!occluders)return;
    std::memset(cover_,0,sizeof cover_);
    for(unsigned i=count_;i-->0;){
        auto& s=spans_[i];
        const unsigned w=s.width,h=s.height,col=s.x/32,shift=s.x%32;
        const uint32_t mask=(1u<<w)-1;
        // Splitting a regular 16x16 cell makes the tile walker replay more
        // setup than it saves. Long prepared columns amortize the extra draw.
        const bool split_candidate=s.hq_rows&&w*h>=192;
        struct Bounds {
            uint32_t bits=0;
            unsigned top=0,bottom=0;
            void add(unsigned value,unsigned y){
                if(!value)return;
                if(!bits)top=y;
                bottom=y+1;bits|=value;
            }
            unsigned crop(unsigned w,unsigned h,Span::Clip& c)const{
                if(!bits)return 0;
                unsigned l=0,r=0;
                while(!(bits&(1u<<l)))++l;
                while(!(bits&(1u<<(w-1-r))))++r;
                c={uint8_t(l),uint8_t(r),uint8_t(top),uint8_t(h-bottom)};
                return (w-l-r)*(bottom-top);
            }
        } halves[4];
        const unsigned left_bits=(1u<<(w/2))-1;
        uint32_t solid_interval=0;
        int solid_top=0,solid_bottom=0;
        if(s.opaque){
            const int left=max(int(s.x),s.solid[0]),right=min(int(s.x+w),s.solid[2]);
            if(left<right)solid_interval=((1u<<(right-left))-1)<<(left-s.x);
            solid_top=s.solid[1]-int(s.y);solid_bottom=s.solid[3]-int(s.y);
        }
        uint32_t visible=0;unsigned top=h,bottom=0;
        for(unsigned y=0;y<h;++y){
            auto* row=cover_[s.y+y];
            uint32_t covered=row[col]>>shift;
            if(shift+w>32)covered|=row[col+1]<<(32-shift);
            const uint32_t bits=mask&~covered;
            if(bits){if(top==h)top=y;bottom=y+1;visible|=bits;}
            if(split_candidate&&bits){
                halves[0].add(bits&left_bits,y);halves[1].add(bits&~left_bits,y);
                halves[2+(y>=h/2)].add(bits,y);
            }
            uint32_t solid=int(y)>=solid_top&&int(y)<solid_bottom?solid_interval:0;
            if(s.solid_cross){
                // In a complete unzoomed cell only the four corner texels
                // can be translucent. Reserve the whole native corner pixel.
                solid|=(y==0||y+1==h)?mask&~(1u|(1u<<(w-1))):mask;
            }
            if(solid){
                row[col]|=solid<<shift;
                if(shift+w>32)row[col+1]|=solid>>(32-shift);
            }
        }
        s.has_split=false;
        if(!visible){s.height=0;++culled_;continue;}
        unsigned left=0,right=0;
        while(!(visible&(1u<<left)))++left;
        while(!(visible&(1u<<(w-1-right))))++right;
        if(w*h-(w-left-right)*(bottom-top)>=16)
            s.clip={uint8_t(left),uint8_t(right),uint8_t(top),uint8_t(h-bottom)};
        if(split_candidate){
            unsigned best=(w-left-right)*(bottom-top);
            for(unsigned axis=0;axis<4;axis+=2){
                Span::Clip a{},b{};
                const unsigned area_a=halves[axis].crop(w,h,a),area_b=halves[axis+1].crop(w,h,b);
                if(area_a&&area_b&&area_a+area_b+(s.has_split?0:128)<best){
                    best=area_a+area_b;s.split[0]=a;s.split[1]=b;s.has_split=true;
                }
            }
        }
    }
    unsigned kept=0;
    for(unsigned i=0;i<count_;++i)if(spans_[i].height){
        if(kept!=i)spans_[kept]=spans_[i];
        ++kept;
    }
    count_=kept;
}

void ObjectVideoRef::order_hq(){
    // Sort only inside a contiguous group with no shared native pixel.
    // The native-to-canvas map has shared integer edges; disjoint spans stay
    // disjoint after clipping and scaling, including alpha-blended sprites.
    auto& work=hq_work_;
    auto sort_group=[&](unsigned first,unsigned end){
        auto less=[&](unsigned a,unsigned b){
            if(work.sort_key[a]!=work.sort_key[b])return work.sort_key[a]<work.sort_key[b];
            if(spans_[a].hq_cell!=spans_[b].hq_cell)return spans_[a].hq_cell<spans_[b].hq_cell;
            return a<b;
        };
        unsigned gap=1;
        while(gap<(end-first)/3)gap=3*gap+1;
        for(;gap;gap=(gap-1)/3)for(unsigned j=first+gap;j<end;++j){
            const uint16_t index=work.order[j];
            unsigned pos=j;
            while(pos>=first+gap&&less(index,work.order[pos-gap])){
                work.order[pos]=work.order[pos-gap];pos-=gap;
            }
            work.order[pos]=index;
        }
    };
    std::memset(work.row_epoch,0,sizeof work.row_epoch);
    unsigned first=0,epoch=1;
    for(unsigned i=0;i<count_;++i){
        const auto& s=spans_[i];
        // All HQ primitives come from a tile, glyph or one sprite column (<=16 wide).
        const unsigned col=s.x/32,shift=s.x%32;
        const uint32_t mask=(1u<<s.width)-1,head=mask<<shift,tail=shift?mask>>(32-shift):0;
        for(unsigned y=s.y;y<unsigned(s.y+s.height);++y){
            const auto* row=program_+10*y;
            if(work.row_epoch[y]==epoch&&((row[col]&head)||(tail&&(row[col+1]&tail)))){
                sort_group(first,i);first=i;++epoch;break;
            }
        }
        for(unsigned y=s.y;y<unsigned(s.y+s.height);++y){
            auto* row=program_+10*y;
            if(work.row_epoch[y]!=epoch){
                std::memset(row,0,10*sizeof(*row));work.row_epoch[y]=uint16_t(epoch);
            }
            row[col]|=head;if(tail)row[col+1]|=tail;
        }
        const int w=grid.x[s.x+s.width]-grid.x[s.x],h=grid.y[s.y+s.height]-grid.y[s.y];
        int origin;
        const unsigned dy=unsigned(s.vertical_transform(h,origin));
        // At equal destination width, source width and reflection determine A.
        const unsigned source_width=s.hq_width?s.hq_width:s.width;
        work.sort_key[i]=(dy<<22)|(unsigned(w)<<16)|(unsigned(h)<<7)|
                         (unsigned(s.mirror)<<5)|source_width;
        work.order[i]=uint16_t(i);
    }
    sort_group(first,count_);
}
bool ObjectVideoRef::build_hq(const ObjectScene& scene,ObjectVideoIo io,bool ordered){
    // A material may have different palettes in disjoint rows. Adjacent rows
    // use the same sampling matrix and meet exactly on an output pixel boundary.
    struct Cached {uint32_t book=0,at=0;uint16_t row=0,pal=256;};
    Cached palettes[32]{};
    int16_t color_ids[256];for(auto& id:color_ids)id=-2;
    uint32_t last[48];std::memset(last,255,sizeof last);
    std::memset(hq_work_.phases,0,sizeof hq_work_.phases);
    program_words_=words_=pixels_=0;
    program_[program_words_++]=FtCommands::dlstart_code;
    auto emit=[&](uint32_t word){
        unsigned op=word>>24;
        if(op<48){
            if(last[op]==word)return true;
            last[op]=word;
        }
        if(words_+4>dl_capacity)return exceed("HQ DISPLAY LIST CAPACITY");
        program_[program_words_++]=word;++words_;return true;
    };
    const uint32_t prefix[]={0x02000000|background_,0x1b000000,
        0x1c000000|(canvas::width<<12)|canvas::height,0x26000007,0x04ffffff,0x100000ff,
        0x2000000f,0x09000700,0x0b000014,0x05000000,0x1f000001};
    for(auto w:prefix)if(!emit(w))return false;
    for(unsigned i=0,piece=0;i<count_;){
        const auto& s=spans_[ordered?hq_work_.order[i]:i];
        const auto& clip=s.has_split?s.split[piece]:s.clip;
        if(s.has_split&&!piece)piece=1;
        else{++i;piece=0;}
        const unsigned base=s.hq_cell;
        const bool strip=s.hq_rows!=0;
        const int cell=s.stride,tw=2*cell,th=s.texture_height();
        const int u=(s.source-base)%cell;
        int x=grid.x[s.x];const int y=grid.y[s.y];
        const int w=grid.x[s.x+s.width]-x,h=grid.y[s.y+s.height]-y;
        const int u0=u*2,u1=(u+(s.hq_width?s.hq_width:s.width))*2;
        // Pixel centres; integer shared edges prevent seams between adjacent
        // glyphs and tile fragments. A repeated native row samples its centre.
        const int dx=((u1-u0)*256+w/2)/w;
        int cx=s.mirror?u1*256-1-dx/2:u0*256+dx/2;
        int draw_width=w;
        if(s.hq_edges){
            // Crop in destination space so clipping or fractional zoom never
            // changes which texel is sampled at a surviving output pixel.
            const int begin=(s.hq_edges>>4)*512,end=(cell-(s.hq_edges&15))*512;
            const int first=cx<begin?(begin-cx+dx-1)/dx:0;
            const int stop=cx+dx*(w-1)>=end?max(0,(end-cx+dx-1)/dx):w;
            if(first>=stop)continue;
            x+=first;cx+=first*dx;draw_width=stop-first;
        }
        const int clip_left=max(x,grid.x[s.x+clip.left]);
        const int clip_right=min(x+draw_width,grid.x[s.x+s.width-clip.right]);
        if(clip_left>=clip_right)continue;
        cx+=(clip_left-x)*(s.mirror?-dx:dx);x=clip_left;draw_width=clip_right-clip_left;
        const unsigned clip_top=grid.y[s.y+clip.top]-y,clip_end=grid.y[s.y+s.height-clip.bottom]-y;
        int cy;const int delta=s.vertical_transform(h,cy);
        // Tile and glyph banks are arrays of equal-size P8 cells. VERTEX2II
        // selects a cell in the draw itself. At x >= 512 use the full Q4 vertex.
        unsigned slot=0;uint32_t texture=base;
        if(!strip&&x<512&&y+h<=512&&last[1]!=(0x01000000|base)){
            slot=s.hq_tile_slot;texture-=slot*tw*th;
        }
        // A strip always uses CELL 0. With nearest filtering, its layout may
        // share a height with other strips if every sampled row is in bounds.
        // Keep the real height whenever fixed-point rounding reaches BORDER.
        const int last_row=cy+delta*(h-1);
        const unsigned layout_rows=strip&&min(cy,last_row)>=0&&max(cy,last_row)<th*256?511:th;
        const uint32_t shape[]={0x07000000|(16u<<19)|(unsigned(tw)<<9)|layout_rows,
            0x15000000|(uint32_t(s.mirror?-dx:dx)&0x1ffff),0x17000000|hq_phase(cx,s.mirror?-dx:dx,draw_width,last[0x17]),
            0x19000000|(uint32_t(delta)&0x1ffff),0x01000000|texture};
        for(auto word:shape)if(!emit(word))return false;
        const uint32_t token=s.hq_material;
        auto& color_id=color_ids[s.palette];
        if(color_id==-2)color_id=int16_t(io.hq->color_id(scene.colors+s.palette*16));
        const auto* baked=io.hq->variant(token,color_id);
        uint32_t baked_at=0;
        if(baked){
            const auto ready=baked_palette(baked->address(),io,baked_at);
            if(ready==ObjectReady::pending){pending_=true;continue;}
            if(ready!=ObjectReady::ready)return fail("HQ ARGB8888 DMA");
        }
        auto draw_band=[&](unsigned start,unsigned rows,uint32_t palette){
            unsigned end=start+rows;
            if(start<clip_top)start=clip_top;
            if(end>clip_end)end=clip_end;
            if(start>=end)return true;
            rows=end-start;
            const uint32_t vertex=slot?0x80000000|(uint32_t(x)<<21)|(uint32_t(y+start)<<12)|slot:
                0x40000000|(uint32_t(x*16)<<15)|uint32_t((y+start)*16);
            const uint32_t part[]={0x2a000000|palette,0x1a000000|hq_phase(cy+delta*int(start),delta,rows,last[0x1a]),
                0x29000000|(unsigned(draw_width)>>9<<2)|(rows>>9),
                0x08000000|((unsigned(draw_width)&511)<<9)|(rows&511),vertex};
            for(auto word:part)if(!emit(word))return false;
            return true;
        };
        if(baked&&baked->single_count()&&min(cy,last_row)>=0&&max(cy,last_row)<th*256){
            if(!draw_band(0,h,baked_at))return false;
            pixels_+=draw_width*h;continue;
        }
        const bool hot=token>>31;
        const uint32_t at=token&0x7fffffff;
        const uint8_t* record=nullptr;
        if(hot){
            if(at+2>io.hq->hot_bytes)return fail("HQ MATERIAL RANGE");
            record=io.hq->hot+at;
        }else{
            if(at+2>io.hq->cold_bytes||!io.cold_material)return fail("HQ MATERIAL RANGE");
            auto ready=io.cold_material(io.context,at,&record);
            if(ready==ObjectReady::pending){pending_=true;continue;}
            if(ready==ObjectReady::capacity)return exceed("HQ MATERIAL CACHE CAPACITY");
            if(ready!=ObjectReady::ready||!record)return fail("HQ MATERIAL READ");
        }
        auto u16=[](const uint8_t* p){return unsigned(p[0])|(unsigned(p[1])<<8);};
        const unsigned bytes=u16(record);
        if(bytes<6||(bytes&1)||bytes>(hot?io.hq->hot_bytes-at:min(2048-(at&2047),io.hq->cold_bytes-at)))
            return fail("HQ MATERIAL LENGTH");
          auto boundary=[&](int limit){
              const int edge=limit*256;
              // Most cells use a single palette. Both row boundaries are
              // outside the sampled interval and need no binary search.
              if(delta<0){
                  if(cy<edge)return 0;
                  if(last_row>=edge)return h;
              }else{
                  if(cy>=edge)return 0;
                  if(last_row<edge)return h;
              }
              int l=1,r=h-1;
              while(l<r){int m=(l+r)/2;int v=cy+delta*m;
                  if(delta<0?v>=edge:v<edge)l=m+1;else r=m;
              }
              return l;
          };
        unsigned pos=2,palette_offset=0;
        int top=0;
        while(pos<bytes){
            if(bytes-pos<4)return fail("HQ MATERIAL HEADER");
            const int bottom=int(u16(record+pos));const unsigned n=u16(record+pos+2);
            if(bottom<=top||bottom>th||!n||n>256||(hot?4:2*n)>bytes-pos-4)return fail("HQ MATERIAL ROWS");
            const int start=delta<0?boundary(bottom):boundary(top);
            const int stop=delta<0?boundary(top):boundary(bottom);
            if(start<stop){
                auto& p=palettes[(token^(token>>11)^s.palette^pos)&31];
                if(!baked&&(p.book!=token||p.row!=pos||p.pal!=s.palette)){
                    const auto* native=scene.colors+s.palette*16;
                    const uint8_t* recipes=record+pos+4;
                    uint32_t recipe_book=at;unsigned recipe_from=pos+4;
                    if(hot){
                        const uint32_t ref=u16(recipes)|(u16(recipes+2)<<16);
                        recipe_book=ref;recipe_from=2;
                        if(ref>=io.hq->cold_bytes||!io.cold_material)return fail("HQ MIX RANGE");
                        const auto ready=io.cold_material(io.context,ref,&recipes);
                        if(ready==ObjectReady::pending){pending_=true;top=bottom;pos+=8;palette_offset+=4*n;continue;}
                        if(ready==ObjectReady::capacity)return exceed("HQ MATERIAL CACHE CAPACITY");
                        if(ready!=ObjectReady::ready||!recipes||u16(recipes)!=2+2*n)return fail("HQ MIX READ");
                        recipes+=2;
                    }
                    for(unsigned k=0;k<n;++k)palette_[k]=hq_argb8888(native,u16(recipes+k*2));
                    const bool ok=io.live_palette?io.live_palette(io.context,palette_,n,native,recipe_book,recipe_from,&p.at):
                        io.palette(io.context,palette_,n,&p.at);
                    if(!ok)return exceed("HQ ARGB8888 PALETTES");
                    p.book=token;p.row=uint16_t(pos);p.pal=uint16_t(s.palette);
                }
                const unsigned rows=unsigned(stop-start);
                if(baked&&(palette_offset+4*n>io.hq->palette_page-(baked->address()&(io.hq->palette_page-1))))
                    return fail("HQ BAKED PALETTE BOUNDS");
                if(!draw_band(start,rows,baked?baked_at+palette_offset:p.at))return false;
            }
            top=bottom;pos+=hot?8:4+2*n;palette_offset+=4*n;
        }
        if(top!=th)return fail("HQ MATERIAL HEIGHT");
        pixels_+=draw_width*h;
    }
    for(unsigned i=0;i<fix_count_;++i){
        const auto& f=fix_parts_[i];const auto& p=*f.part;
        const uint32_t draw[]={0x01000000|uint32_t(f.bank+(p.tex&32767)),0x2a000000|uint32_t(f.bank+(p.pal&32767)),
            0x07800000u|(uint32_t(p.w)<<9)|p.h,0x15000100,0x17000080,0x19000100,0x1a000080,
            0x29000000,0x08000000|(uint32_t(p.w)<<9)|p.h,0x40000000|(uint32_t(p.x)<<19)|(uint32_t(p.y)<<4)};
        for(auto word:draw)if(!emit(word))return false;
        pixels_+=unsigned(p.w)*p.h;
    }
    if(!emit(0x21000000))return false;
    words_+=3;return true;
}
bool ObjectVideoRef::build(bool point_handles){
    // Compile the exact GPU program once. Capacity checks happen without I/O;
    // draw only transmits the ready packet after the previous swap retires.
    words_=pixels_=program_words_=0;uint32_t states[64]{},valid[2]{};
    auto packet=[&](const uint32_t* data,unsigned count){
        if(count>3072-program_words_)return exceed("OBJECT COMMAND CAPACITY");
        std::memcpy(program_+program_words_,data,count*4);program_words_+=count;return true;};
    // Одно слово кладётся прямо в буфер: при -Os вызов packet с memcpy на каждое слово списка
    // стоил больше самой проверки состояния.
    auto emit=[&](uint32_t word){unsigned op=word>>24;
        if(op<64&&op!=0x26){uint32_t bit=1u<<(op&31);if((valid[op/32]&bit)&&states[op]==word)return true;
            valid[op/32]|=bit;states[op]=word;}
        ++words_;
        if(program_words_>=sizeof program_/sizeof program_[0])return exceed("OBJECT COMMAND CAPACITY");
        program_[program_words_++]=word;return true;};
    auto offset=[&](unsigned op,int phase,int step,int length,bool single){
        if(single&&(valid[0]&(1u<<op))){
            // Every sample has to remain inside the same 1x1 texel.
            // The fixed nearest-neighbour axis is monotonic.
            const unsigned previous=states[op]&0xffffff;
            if(previous<256&&unsigned(int(previous)+step*(length-1))<256)return true;
        }
        return emit((op<<24)|(uint32_t(phase)&0xffffff));
    };
    // Reserve four shapes per frequently sampled 128-byte constant bank.
    // Identify frequent banks in one bounded pass when the main list is full.
    struct PointBank {uint32_t source;unsigned votes,defined;};
    PointBank point_banks[3]{};
    if(point_handles)for(unsigned n=0;n<count_;++n){
        const auto& s=spans_[n];
        if(s.width!=1||s.height!=1)continue;
        const uint32_t source=s.source&~127u;
        PointBank* target=nullptr;
        for(auto& bank:point_banks){
            if(bank.votes&&bank.source==source){target=&bank;break;}
            if(!bank.votes&&!target)target=&bank;
        }
        if(target){target->source=source;++target->votes;}
        else for(auto& bank:point_banks)--bank.votes;
    }
    auto select_handle=[&](unsigned handle){return emit(0x05000000|handle);};
    uint32_t prefix[]={0x04ffffff,0x100000ff,
        0x2000000f,0x09000700,0x0b000014,0x05000000,0x1f000001};
    const uint32_t begin=FtCommands::dlstart_code;if(!packet(&begin,1))return false;
    if(!emit(0x02000000|background_)||!emit(0x1b000000))return fail("OBJECT GPU CLEAR");
    if(!emit(0x1c000000|(canvas::width<<12)|canvas::height)||!emit(0x26000007))return fail("OBJECT GPU CLEAR");
    for(auto word:prefix)if(!emit(word))return fail("OBJECT GPU BEGIN");
    // Set the base sampling matrix once. B and D stay zero. The grid's
    // reflections and repeats only change A/E. C/F below supply the
    // sampling phase of each span, including clipping. The Q8 steps are
    // exact, so they go straight into the list (no coprocessor inverse).
    if(count_){
        if(!emit(0x15000000|sample_x)||!emit(0x16000000)||!emit(0x18000000)||!emit(0x19000000|sample_y))
            return fail("OBJECT GPU MATRIX");
    }
    int matrix_x=1,matrix_y=1;unsigned constant_end=0;bool constant_run=false,translated=false;
    for(unsigned n=0;n<count_;++n){const auto& s=spans_[n];int left=legacy_x(s.x),right=legacy_x(s.x+s.width),top=legacy_y(s.y),bottom=legacy_y(s.y+s.height);
        if(words_+3>dl_capacity)return exceed("OBJECT DISPLAY LIST CAPACITY");
        pixels_+=unsigned((right-left)*(bottom-top));
        int px=sample_x*left-phase_x-256*(int(s.x)-8),py=sample_y*top-phase_y-256*int(s.y);
        // Runs of single-pixel sources can repeat along both axes. Their
        // matrix offsets stay fixed while CELL selects each source pixel.
        if(n>=constant_end){constant_end=n;while(constant_end<count_&&spans_[constant_end].width==1&&spans_[constant_end].height==1)++constant_end;
            constant_run=constant_end-n>=4;}
        int mx=constant_run?0:s.mirror?-1:1,my=constant_run?0:s.step;
        int fy=my<0?int(s.height)*256-1-py:my?py:0;
        int fx=mx<0?int(s.width)*256-1-px:mx?px:0;
        const unsigned stride=constant_run?1u:s.stride;
        const unsigned height=my?s.height:1u;
        uint32_t layout[]={0x07000000|(format_<<19)|(stride<<9)|height,0x28000000};
        // With CELL zero and nearest sampling, extra rows cannot affect the
        // clipped span. The one-byte CELL banks still require a height of one.
        const uint32_t current_layout=states[7];
        if(!constant_run&&(current_layout>>9)==(layout[0]>>9)&&(current_layout&511)>=height)
            layout[0]=current_layout;
        PointBank* bank=nullptr;
        const unsigned width=right-left,output_height=bottom-top;
        if(point_handles&&constant_run&&width>=3&&width<=4&&output_height>=3&&output_height<=4)for(auto& entry:point_banks)
            if(entry.votes&&entry.source==(s.source&~127u)){bank=&entry;break;}
        if(!bank){
            if(point_handles&&!select_handle(0))return false;
            for(auto word:layout)if(!emit(word))return fail("OBJECT GPU LAYOUT");
        }
        if(mx!=matrix_x){
            if(!emit(0x15000000|(uint32_t(mx*sample_x)&0x1ffff)))return false;
            matrix_x=mx;
        }
        if(my!=matrix_y){
            if(!emit(0x19000000|(uint32_t(my*sample_y)&0x1ffff)))return false;
            matrix_y=my;
        }
        if(!offset(0x17,fx,mx*sample_x,right-left,s.width==1)||
           !offset(0x1a,fy,my*sample_y,bottom-top,s.height==1))return fail("OBJECT GPU OFFSET");
        // The constant run is a 128-cell P8 bank of one-byte sources. CELL is
        // encoded in VERTEX2II, avoiding a source-address command per instance.
        uint32_t source=s.source,vertex=0x40000000|(uint32_t(left*16)<<15)|uint32_t(top*16);
        if(constant_run){unsigned qx=unsigned(left)&~511u,qy=unsigned(top)&~511u;
            if(qx||qy||translated){if(!emit(0x2b000000|qx*16)||!emit(0x2c000000|qy*16))return fail("OBJECT GPU TRANSLATE");}
            translated=qx||qy;source&=~127u;vertex=0x80000000|(uint32_t(left&511)<<21)|(uint32_t(top&511)<<12)|(s.source&127);
        }else if(translated){if(!emit(0x2b000000)||!emit(0x2c000000))return fail("OBJECT GPU TRANSLATE RESET");translated=false;}
        uint32_t shape[]={0x01000000|source,0x2a000000|s.palette,
            0x29000000|(uint32_t(right-left)>>9<<2)|(uint32_t(bottom-top)>>9),
            0x08000000|((uint32_t(right-left)&511)<<9)|(uint32_t(bottom-top)&511),
            vertex};
        if(bank){
            const unsigned shape_id=(width-3)*2+output_height-3;
            const unsigned handle=1+unsigned(bank-point_banks)*4+shape_id;
            const unsigned defined=1u<<shape_id;
            if(!(bank->defined&defined)){
                if(!select_handle(handle))return false;
                // These words configure this handle, leaving handle zero's
                // deduplicated layout, source and size states intact.
                const uint32_t settings[]={layout[0],layout[1],shape[0],shape[2],shape[3]};
                if(!packet(settings,5))return false;
                words_+=5;bank->defined|=defined;
            }
            if(!emit(shape[1])||!emit(vertex|(handle<<7)))return false;
            continue;
        }
        for(auto word:shape)if(!emit(word))return fail("OBJECT GPU SHAPE");
    }
    if(!emit(0x21000000))return fail("OBJECT GPU END");
    words_+=3;
    if(words_>dl_capacity)return exceed("OBJECT DISPLAY LIST CAPACITY");
    return true;
}
}
