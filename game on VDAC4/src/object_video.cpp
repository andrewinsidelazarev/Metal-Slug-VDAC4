// SPDX-License-Identifier: MIT
#include "object_video.h"
#include "object_canvas.h"
#include "row_run_clip.h"
#include <cstring>
// Замер стадий prepare() для эмулятора (idf.py -D MS_PREP_PROF=1, отдельная папка сборки): такты спрайтов,
// отсечения, сборки списка и прочего; game.cpp пишет их строкой «MS PREP» раз в окно.
#ifdef MS_PREP_PROF
uint32_t ms_prep_prof[40];
static inline uint32_t prep_cycles(){uint32_t c;asm volatile("rsr %0, ccount":"=a"(c));return c;}
#define PREP_MARK(name) const uint32_t name=prep_cycles()
#define PREP_ADD(slot,since) (ms_prep_prof[slot]+=prep_cycles()-(since))
#define PREP_COUNT(slot,n) (ms_prep_prof[slot]+=(n))
#else
#define PREP_MARK(name)
#define PREP_ADD(slot,since) ((void)0)
#define PREP_COUNT(slot,n) ((void)0)
#endif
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
// Row phase of a span at native y: py = 120*legacy_y(y) - 68 - 256*y = 8j + 4, 0 <= py < 120.
// FT (ft_render_model.py, ft_rd_walk/ft_rd_exec of the FT core): a bitmap row y is drawn when
// vy <= 16y < vy + 16*height, and it samples sy = (E*(16y - vy) >> 4) + F. With F = 0 and the vertex at
// 16*top - r (0 <= r < 16) the rows are still [top, top + height) and row k samples 120k + floor(7.5r).
// Every texel edge 256m - 120k is a multiple of 8, and floor(7.5r) lies in [8j, 8j+7] like py, so no
// edge falls between them: each row takes the same texel as with F = py and the vertex at 16*top.
constexpr unsigned row_rise(unsigned py){const unsigned j=py>>3;return j?j+1:0;}
constexpr bool row_rise_exact(){
    for(unsigned j=0;j<15;++j){const unsigned r=row_rise(8*j+4),v=sample_y*r/16;if(r>15||v<8*j||v>8*j+7)return false;}
    return true;
}
static_assert(sample_y==120&&phase_y%8==4&&row_rise_exact());
// The most output pixels n texels can cover along an axis: a span's box is never larger.
constexpr unsigned box_limit(unsigned n,int step){return (256*n+unsigned(step)-1)/unsigned(step);}
// Наибольший шаг отрезка строк (sprite, clip_row_run): шаг раскладки прямоугольника — шаг * ширина куска
// (не больше 16), он должен поместиться в 10 бит BITMAP_LAYOUT.
constexpr int max_row_step=15;
inline unsigned ctz32(uint32_t v){
#ifdef _MSC_VER
    unsigned n=0;while(!(v&1u)){v>>=1;++n;}return n;
#else
    return unsigned(__builtin_ctz(v));
#endif
}
static_assert(16*max_row_step<=1023);
// Проверка clip_row_run на этапе сборки: строки отрезка внутри куска и строка данных каждой из них —
// как у прежнего разбиения по одной строке (шаги -1, 0, +1 — прежние формулы).
constexpr bool row_clip_matches(int sy,int step,int height,int by,int bh,bool reflect){
    RowClip c{};
    const bool any=clip_row_run(sy,step,height,by,bh,reflect,c);
    bool seen=false;
    for(int i=0;i<height;++i){
        const int logical=sy+step*i;const bool inside=logical>=by&&logical<by+bh;
        if(!inside){if(any&&i>=c.t&&i<c.d)return false;continue;}
        seen=true;
        if(!any||i<c.t||i>=c.d)return false;
        const int data=reflect?bh-1-(logical-by):logical-by,r=i-c.t;
        const int got=c.step>0?c.source_y+int(c.mul)*r:c.step<0?c.source_y+int(c.mul)*(c.d-c.t-1-r):c.source_y;
        if(got!=data||got<0||got>=bh)return false;
    }
    return seen==any;
}
constexpr bool row_clip_exact(){
    for(int step=-4;step<=4;++step)for(int sy=-9;sy<=25;++sy)for(int height=1;height<=7;++height)
        for(int bh=1;bh<=5;++bh)for(int reflect=0;reflect<2;++reflect)
            if(!row_clip_matches(sy,step,height,8,bh,reflect))return false;
    return true;
}
#ifndef _MSC_VER   // MSVC (сборка ПК, k27/dlsim) упирается в предел шагов constexpr; проверку делает сборка ESP
static_assert(row_clip_exact());
#endif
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
ObjectReady ObjectVideo::bank(const ObjectAssets::Range& range,ObjectVideoIo io,uint32_t& texture){
    const uint32_t sector=range.file>>9;
    const unsigned slot=(sector^(sector>>6)^(sector>>12))&(bank_slots-1);
    auto& bank=banks_[slot];
    PREP_COUNT(19,1);
    if(bank.file==range.file&&bank.bytes==range.bytes){texture=bank.texture;return bank.ready;}
    auto& known=known_[slot];
    if(io.touch&&known.bytes==range.bytes&&known.file==range.file&&touched_count_<touch_capacity){
        // Был готов в прошлом кадре: адрес проверит общий touch() после прохода по спрайтам.
        touched_[touched_count_++]={range.file,known.texture,range.bytes};
        texture=known.texture;
        bank={range.file,texture,range.bytes,ObjectReady::ready};
        PREP_COUNT(32,1);
        return ObjectReady::ready;
    }
    texture=no_address;
    PREP_MARK(t_src);
    const auto ready=io.source(io.context,range.file,range.bytes,&texture);
    PREP_ADD(18,t_src);PREP_COUNT(17,1);
    bank={range.file,texture,range.bytes,ready};
    if(io.touch)known=ready==ObjectReady::ready?KnownBank{range.file,texture,range.bytes}:KnownBank{};
    return ready;
}
bool ObjectVideo::palettes(const ObjectScene& scene,const uint8_t* ids,unsigned count,ObjectVideoIo io,uint32_t& out){
    if(!count||count>16)return fail("OBJECT PALETTE COUNT");
    unsigned hash=0;
    for(unsigned n=0;n<count;++n)hash=33*hash+ids[n];
    auto& saved=palette_refs_[(hash^(hash>>8))&(palette_ref_slots-1)];
    if(saved.count==count&&!std::memcmp(saved.ids,ids,count)){out=saved.at;return true;}
    for(unsigned n=0;n<count;++n){
        std::memcpy(palette_+n*16,scene.colors+ids[n]*16,64);palette_[n*16]=0;}
    if(!io.palette(io.context,palette_,count*16,&out))return fail("OBJECT PALETTE UPLOAD");
    saved.at=out;saved.count=count;std::memcpy(saved.ids,ids,count);
    return true;
}
const ObjectAssets::Source* ObjectVideo::column_source(const ObjectSprite& s,const ObjectAssets& assets){
    if(s.column>=381)return assets.find(s.key);
    auto& c=column_sources_[s.column];
    if(c.assets==&assets&&c.generation==assets.generation()&&!std::memcmp(c.key,s.key,sizeof c.key))return c.source;
    c.source=assets.find(s.key);std::memcpy(c.key,s.key,sizeof c.key);c.assets=&assets;c.generation=assets.generation();
    return c.source;
}
bool ObjectVideo::rect(uint32_t source,unsigned stride,uint32_t palette,int x,int y,int width,int height,int step,
                       const int* solid,bool mirror,const uint8_t* mask_rows,unsigned mask_x){
    int a=max(x,8),b=min(x+width,312),t=max(y,0),d=min(y+height,224);
    if(a>=b||t>=d)return true;
    if(count_&&step==1&&!mirror){
        // Продолжение предыдущего прямоугольника вниз: те же столбцы, палитра и шаг строк, данные (и маски
        // непрозрачности) лежат сразу за его последней строкой. Каждый пиксель берёт тот же тексель, что взял
        // бы отдельный прямоугольник, и в том же порядке: рисуется одним (меньше слов списка и работы cull).
        auto& p=spans_[count_-1];
        const uint32_t next=source+uint32_t(a-x)+uint32_t(t-y)*stride;
        const uint8_t* masks=mask_rows?mask_rows+2*(t-y):nullptr;
        if(p.step==1&&!p.mirror&&p.x==a&&p.width==b-a&&p.stride==stride&&p.palette==palette&&p.y+p.height==t&&
           p.source+uint32_t(p.height)*stride==next&&p.opaque==(solid!=nullptr)&&
           (masks?p.mask_rows&&masks==p.mask_rows+2*p.height&&p.mask_x==uint8_t(mask_x+(a-x)):!p.mask_rows)&&
           (!solid||(p.solid[0]==solid[0]&&p.solid[2]==solid[2]&&p.solid[3]==solid[1]))){
            p.height=uint16_t(d-p.y);
            if(solid)p.solid[3]=int16_t(solid[3]);
            ++joined_;
            return true;
        }
    }
    if(count_==span_capacity){
        // A later draw cannot reveal a span hidden by the prefix already
        // collected. Reclaim space once before dropping the whole frame.
        if(!pressure_cull_){pressure_cull_=true;cull(false);}
        if(count_==span_capacity)return exceed("OBJECT SPAN CAPACITY");
    }
    const unsigned crop_x=mirror?x+width-b:a-x,crop_y=step==1?t-y:step==-1?y+height-d:0;
    source+=crop_x+crop_y*stride;
    auto& s=spans_[count_++];s.source=source;s.palette=palette;s.stride=uint16_t(stride);
    s.x=uint16_t(a);s.y=uint16_t(t);s.width=uint16_t(b-a);s.height=uint16_t(d-t);s.step=int8_t(step);s.opaque=solid!=nullptr;s.mirror=mirror;
    s.mask_rows=mask_rows?mask_rows+2*crop_y:nullptr;s.mask_x=uint8_t(mask_x+crop_x);
    if(solid)for(unsigned n=0;n<4;++n)s.solid[n]=int16_t(solid[n]);
    return true;
}
const ZoomColumnCatalog::Entry* ObjectVideo::find_column(const ObjectSprite& s,unsigned phase,const uint8_t* zoom,
                                                         const ZoomColumnCatalog& catalog,ZoomColumnRecipe& recipe){
    if(s.zoom_x==15&&s.zoom_y==255)return nullptr;
    if(!column_keys_.make(s,phase,zoom,recipe))return nullptr;
    const auto* entry=catalog.find(recipe.key);
#ifdef MS_ZCOL_RECORD
    if(!entry&&zcol_miss)zcol_miss(s,phase,recipe);
#endif
    return entry;
}
bool ObjectVideo::sprite(const ObjectSprite& s,const ObjectScene& scene,const ObjectAssets& assets,const uint8_t* zoom,ObjectVideoIo io){
    const unsigned source_height=16u*unsigned(min(s.rows,32));
    const bool on_screen_x=s.x<312&&s.x+s.zoom_x+1>8;
    if(!on_screen_x&&!s.kind&&io.hint&&io.strips)hint_strip(s,assets,io);
    if(unlimited_front_&&!on_screen_x)return true;
    const int origin=int(s.y)-16;
    const bool on_screen_y=(origin<224&&origin+int(source_height)>0)||
                           (origin-512<224&&origin-512+int(source_height)>0);
    if(unlimited_front_&&!on_screen_y)return true;
    ZoomColumnRecipe recipe{};
    const auto* entry=io.columns&&on_screen_x&&on_screen_y?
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
        sprite_catalog_=true;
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
            opacity_rows(io,range.file+range.offset,stride,source_height):nullptr;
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
        // Шаг отрезка — любой до max_row_step: при сжатии до 50 % и меньше строки источника идут через
        // одну-две, и отрезок с шагом рисуется одним прямоугольником на кусок, а не строкой на прямоугольник.
        int step=1;unsigned end=at+1;
        if(end<224&&rows_[end]>=0&&rows_[end]-source>=-max_row_step&&rows_[end]-source<=max_row_step)step=rows_[end]-source;
        while(end<224&&rows_[end]>=0&&rows_[end]==source+step*int(end-at))++end;
        row_runs_[row_run_count_++]={int16_t(source),uint8_t(at),uint8_t(end-at),int8_t(step)};
        const unsigned first=unsigned(min(source,rows_[end-1]))>>4,last=unsigned(max(source,rows_[end-1]))>>4;
        for(unsigned row=first;row<=last;++row)needed_rows_|=1u<<row;
        at=end;
    }
    }
    PREP_ADD(27,t_runs);
    PREP_MARK(t_find);
    const auto* resource=extra_rows?nullptr:column_source(s,assets);
    PREP_ADD(20,t_find);PREP_COUNT(21,1);
    if(!resource&&!assets.universal())return fail("OBJECT SOURCE NOT PREPARED");
    if(!resource)++universal_;
    if(resource&&(resource->width!=16||resource->height!=source_height))return fail("OBJECT SOURCE GEOMETRY");
    const auto* runs=column_runs[s.zoom_x].runs;const unsigned run_count=column_runs[s.zoom_x].count;
    // Без каталога (универсальный источник) обходятся только ряды тайлов, видимые на экране.
    const unsigned parts=resource?resource->count:32;
    uint32_t rows_left=resource?0:needed_rows_;
    // A background source with a strip in the DAT: its parts lie one after another in the strip.
    const auto* strip=resource&&!s.kind&&io.strips?io.strips->find(resource->first,resource->count):nullptr;
    unsigned strip_at=0;
    for(unsigned k=0;;++k){
        unsigned n=k;
        if(resource){if(k>=parts)break;}
        else{if(!rows_left)break;n=ctz32(rows_left);rows_left&=rows_left-1;}
        ObjectAssets::Part p{};ObjectAssets::Range range{};unsigned palette_first=0,palette_count;uint8_t direct_palette=0;bool mirror=false,reflect_y=false;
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
            bool nonempty;if(!assets.tile(code,range,nonempty))return fail("OBJECT UNIVERSAL BANK");if(!nonempty)continue;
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
                const int sy=row.source,step=row.step;
                RowClip clip{};
                if(!clip_row_run(sy,step,row.height,by,bh,reflect_y,clip))continue;
                const int t=clip.t,d=clip.d;
                const unsigned target=row.top;
                if(!resolved){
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
                    if(io.opacity&&bw<=16){PREP_MARK(t_op);mask_rows=opacity_rows(io,resource?piece:range.file+range.offset,bw,bh);PREP_ADD(14,t_op);PREP_COUNT(15,1);}
                    resolved=true;
                }
                const int source_y=clip.source_y;
                // Строки через одну и больше: шаг раскладки — mul строк куска. Маски строк и непрозрачный
                // прямоугольник у такого прямоугольника не заводятся: cull только не скроет за ним другие.
                const bool rows_in_step=clip.mul>1;
                if(rows_in_step){if(bw*clip.mul>1023)return fail("OBJECT ROW STEP");++progressions_;}
                uint32_t source=texture+source_y*bw+(mirror?bw-(b-bx):a-bx);int solid[4];const int* opaque=nullptr;
                if(p.solid()&&!rows_in_step){
                    int ox=p.solid_x(),oy=p.solid_y(),ow=p.solid_width(),oh=p.solid_height();
                    int sl=max(a,bx+ox),sr=min(b,bx+ox+ow),st=t,sd=d;
                    if(step==1){st=max(t,by+oy-sy);sd=min(d,by+oy+oh-sy);}
                    else if(step==-1){st=max(t,sy-(by+oy+oh-1));sd=min(d,sy-(by+oy)+1);}
                    else if(sy<by+oy||sy>=by+oy+oh)sd=st;
                    if(sl<sr&&st<sd){solid[0]=s.x+run.out+sl-run.source;solid[1]=target+st;
                        solid[2]=s.x+run.out+sr-run.source;solid[3]=target+sd;opaque=solid;}
                }
                if(!rect(source,bw*clip.mul,palette,x,target+t,b-a,d-t,clip.step,opaque,mirror,
                         mask_rows&&!rows_in_step?mask_rows+2*source_y:nullptr,mirror?bw-(b-bx):a-bx))return false;
            }
        }
    }
    return true;
}
void ObjectVideo::cull(bool trim_edges){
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
        if(trim_edges){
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
ObjectReady ObjectVideo::prepare(const ObjectScene& scene,const ObjectAssets& assets,const uint8_t* zoom,ObjectVideoIo io,uint32_t hud){
    if(diag_table_)std::memset(diag_keys_,0,sizeof diag_keys_);
    diag_parts_=diag_bytes_=0;
    through_=io.build_while_loading&&!io.dependencies_only;blocked_=false;
    for(auto& o:origin_)o=0;
    count_=joined_=progressions_=words_=culled_=pixels_=universal_=column_matches_=program_words_=0;error_="";pending_=over_capacity_=pressure_cull_=false;background_=scene.colors[4095]&0xffffff;
    if(!zoom||!io.source||!io.palette||scene.count>381||scene.bios_font>1||(hud&3)||hud>0x300000-320*224||
       (io.palette_format!=15&&io.palette_format!=16)||io.hq){fail("OBJECT VIDEO STATE");return ObjectReady::failed;}   // HQ (xBRZ) убран: DAT без него
    // Keep the extra metadata lookup and pixel-accurate tests on dense frames.
    if(scene.count<96)io.opacity=nullptr;
    format_=io.palette_format;
    for(auto& bank:banks_)bank.bytes=0;
    for(auto& palette:palette_refs_)palette.count=0;
    touched_count_=0;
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
    const bool remember=!io.dependencies_only&&unlimited_front_;
    if(!io.dependencies_only)seen_epoch_=0;   // до успешного конца этой подготовки старым записям не верим
    const bool skip=io.skip_unchanged&&io.dependencies_only&&unlimited_front_&&seen_epoch_;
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
        const unsigned made=count_+joined_;sprite_catalog_=false;
        const bool drawn=sprite(s,scene,assets,zoom,io);
        if(count_+joined_>made){++origin_[4];origin_[s.zoom_x==15&&s.zoom_y==255?3:sprite_catalog_?1:2]+=count_+joined_-made;}
        if(!drawn){touch_banks(io);return over_capacity_?ObjectReady::capacity:ObjectReady::failed;}
        if(remember&&s.column<381)
            seen_[s.column]={seen_next_,fingerprint(s),s.x,s.y,s.rows,s.zoom_x,s.zoom_y,uint8_t(phase)};
    }
    PREP_ADD(io.dependencies_only?1:0,t_sprites);
    if(touched_count_){
        PREP_MARK(t_touch);
        const bool fine=touch_banks(io);
        PREP_ADD(35,t_touch);PREP_COUNT(33,1);
        if(!fine){
            // Банк из кэша прошлых кадров вытеснен или переехал: кадр заново, каждый банк — через source().
            PREP_COUNT(34,1);
            for(auto& known:known_)known.bytes=0;
            io.touch=nullptr;
            return prepare(scene,assets,zoom,io,hud);
        }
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
    origin_[0]=hud_range_count_;
    PREP_ADD(4,t_hud);
    PREP_COUNT(6,count_);
#ifdef MS_PREP_PROF
    // Замер: соседние в списке прямоугольники, которые продолжают друг друга вниз (тот же x, ширина, шаг строк,
    // палитра; данные и маски вплотную) — их можно было бы рисовать одним. 36: без opaque, 37: оба opaque.
    for(unsigned i=1;i<count_;++i){const auto& a=spans_[i-1];const auto& b=spans_[i];
        if(a.x!=b.x||a.width!=b.width||a.stride!=b.stride||a.palette!=b.palette||a.step!=1||b.step!=1||a.mirror||b.mirror)continue;
        if(b.y!=a.y+a.height||b.source!=a.source+uint32_t(a.height)*a.stride)continue;
        if((a.mask_rows||b.mask_rows)&&(b.mask_rows!=a.mask_rows+2*a.height||b.mask_x!=a.mask_x))continue;
        if(a.opaque!=b.opaque)continue;
        PREP_COUNT(a.opaque?37:36,1);
    }
    PREP_COUNT(38,joined_);
#endif
#ifdef MS_VIDEO_VERIFY
    if(verify_spans){
        verify_count=count_;verify_pressure=pressure_cull_;
        for(unsigned n=0;n<count_;++n){const auto& s=spans_[n];
            verify_spans[n]={s.source,s.palette,s.stride,s.x,s.y,s.width,s.height,s.step,s.mirror};}
    }
#endif
    origin_[5]=count_;
    {PREP_MARK(t_cull);cull(true);PREP_ADD(2,t_cull);}
    PREP_COUNT(7,count_);PREP_COUNT(5,1);PREP_COUNT(8,scene.count);
    PREP_MARK(t_build);
    first_pass_words_=0;
    if(!build()){
        if(!over_capacity_)return ObjectReady::failed;
        first_pass_words_=words_;first_over_at_=over_at_;word_mix(first_mix_);
        over_capacity_=false;error_="";
        if(!build(true))return over_capacity_?ObjectReady::capacity:ObjectReady::failed;
    }
    PREP_ADD(3,t_build);
    if(remember)seen_epoch_=seen_next_;
    return pending_?ObjectReady::pending:ObjectReady::ready;   // pending here: built(), banks still loading
}
bool ObjectVideo::draw(FtCommands& commands){
    if(*error_||pending_||!program_words_)return false;
    if(!commands.words(program_,program_words_)||!commands.swap())return fail("OBJECT GPU SUBMIT");
    return true;
}
const uint32_t* ObjectVideo::hq_display_list(unsigned& bytes){
    bytes=0;
    if(*error_||pending_||!program_words_||program_[0]!=FtCommands::dlstart_code||program_words_+2>dl_capacity)return nullptr;
    // Match the existing FIFO swap epilogue exactly, excluding CMD_DLSTART.
    program_[program_words_]=0x2b000000;
    program_[program_words_+1]=0x2c000000;
    program_[program_words_+2]=0;
    bytes=4*(program_words_+2);
    return program_+1;
}
bool ObjectVideo::build(bool point_handles){
    // Compile the exact GPU program once. Capacity checks happen without I/O;
    // draw only transmits the ready packet after the previous swap retires.
    words_=pixels_=program_words_=points_=0;over_at_=count_;point_handles_=point_handles;uint32_t states[64]{},valid[2]{};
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
        // Past the hardware list the frame is rejected below anyway; the rest is
        // still compiled (up to the 3072-word work buffer) to measure the need.
        if(words_+3>dl_capacity&&over_at_==count_)over_at_=n;
        pixels_+=unsigned((right-left)*(bottom-top));
        int px=sample_x*left-phase_x-256*(int(s.x)-8),py=sample_y*top-phase_y-256*int(s.y);
        // Runs of single-pixel sources can repeat along both axes. Their
        // matrix offsets stay fixed while CELL selects each source pixel.
        if(n>=constant_end){constant_end=n;while(constant_end<count_&&spans_[constant_end].width==1&&spans_[constant_end].height==1)++constant_end;
            constant_run=constant_end-n>=4;}
        points_+=constant_run;
        int mx=constant_run?0:s.mirror?-1:1,my=constant_run?0:s.step;
        int fy=my<0?int(s.height)*256-1-py:my?py:0;
        int fx=mx<0?int(s.width)*256-1-px:mx?px:0;
        // The row phase goes into the vertex (1/16 px) instead of BITMAP_TRANSFORM_F: one word less per
        // span. See row_rise below; flipped and one-row spans keep F.
        unsigned rise=0;
        if(compact_&&my==1&&s.height>1&&(py&7)==4&&py>=0&&py<sample_y){rise=row_rise(unsigned(py));fy=0;}
        const unsigned stride=constant_run?1u:s.stride;
        const unsigned height=my?s.height:1u;
        uint32_t layout[]={0x07000000|(format_<<19)|(stride<<9)|height,0x28000000};
        // With CELL zero and nearest sampling, extra rows cannot affect the
        // clipped span. The one-byte CELL banks still require a height of one.
        const uint32_t current_layout=states[7];
        const bool layout_reuse=!constant_run&&(current_layout>>9)==(layout[0]>>9)&&(current_layout&511)>=height;
        // Padded box: when the span's texels end at the edge of its layout (the whole row; for mirrored and
        // flipped spans the start of the row or column), the box may be the largest these texels can cover:
        // the extra column or row samples outside the layout, and BORDER makes it transparent. Neighbouring
        // spans of the same texel size (whole 16x16 tiles) then share one box and need no size words.
        // Taken only when it saves words; one-texel spans keep their exact box (offset() may then keep an
        // earlier phase that leaves the extra pixel inside the texel).
        unsigned box_w=unsigned(right-left),box_h=unsigned(bottom-top);
        bool exact_layout=false;
        if(compact_&&!constant_run){
            const bool pad_x=s.width>1&&(mx<0||s.width==stride),pad_y=s.height>1&&my!=0;
            if(pad_x||pad_y){
                const unsigned w2=pad_x?box_limit(s.width,sample_x):box_w,h2=pad_y?box_limit(s.height,sample_y):box_h;
                auto size_words=[&](unsigned w,unsigned h){
                    const uint32_t hi=0x29000000|(w>>9<<2)|(h>>9),lo=0x08000000|((w&511)<<9)|(h&511);
                    return unsigned(!(valid[1]&(1u<<9))||states[0x29]!=hi)+unsigned(!(valid[0]&(1u<<8))||states[8]!=lo);};
                const bool exact=pad_y&&my>0;   // the row after the span must be outside the layout
                const unsigned plain=size_words(box_w,box_h)+unsigned(!layout_reuse);
                const unsigned padded=size_words(w2,h2)+unsigned(exact?!((valid[0]&(1u<<7))&&current_layout==layout[0]):!layout_reuse);
                if(padded<plain){box_w=w2;box_h=h2;exact_layout=exact;}
            }
        }
        if(layout_reuse&&!exact_layout)layout[0]=current_layout;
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
        uint32_t source=s.source,vertex=0x40000000|(uint32_t(left*16)<<15)|(uint32_t(top*16-int(rise))&0x7fffu);
        if(constant_run){unsigned qx=unsigned(left)&~511u,qy=unsigned(top)&~511u;
            if(qx||qy||translated){if(!emit(0x2b000000|qx*16)||!emit(0x2c000000|qy*16))return fail("OBJECT GPU TRANSLATE");}
            translated=qx||qy;source&=~127u;vertex=0x80000000|(uint32_t(left&511)<<21)|(uint32_t(top&511)<<12)|(s.source&127);
        }else if(translated){if(!emit(0x2b000000)||!emit(0x2c000000))return fail("OBJECT GPU TRANSLATE RESET");translated=false;}
        uint32_t shape[]={0x01000000|source,0x2a000000|s.palette,
            0x29000000|(box_w>>9<<2)|(box_h>>9),
            0x08000000|((box_w&511)<<9)|(box_h&511),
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
void ObjectVideo::word_mix(unsigned (&mix)[10])const{
    for(auto& m:mix)m=0;
    for(unsigned n=1;n<program_words_;++n){const uint32_t w=program_[n];
        if(w>>30){++mix[1];continue;}
        switch(w>>24){
        case 0x01:++mix[0];break;
        case 0x2a:++mix[2];break;
        case 0x08:case 0x29:++mix[3];break;
        case 0x17:case 0x1a:++mix[4];break;
        case 0x07:case 0x28:++mix[5];break;
        case 0x15:case 0x16:case 0x18:case 0x19:++mix[6];break;
        case 0x2b:case 0x2c:++mix[7];break;
        case 0x05:++mix[8];break;
        default:++mix[9];
        }
    }
}
}
