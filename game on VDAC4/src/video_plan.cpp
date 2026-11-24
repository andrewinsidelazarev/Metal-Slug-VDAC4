// SPDX-License-Identifier: MIT
#include "video_plan.h"
#include <cstring>
#ifndef NG_TARGET
#include <cstdio>
#endif
static MsVideoPlan* active;
static uint32_t serials[512], frames, peak_strips, peak_palettes;
static uint32_t owners[381],writers[381];
static uint32_t source_serials[381];
extern "C" const uint32_t* ms_plan_writers(){return writers;}
extern "C" const uint32_t* ms_plan_contexts(){return owners;}
extern "C" const uint32_t* ms_plan_source_serials(){return source_serials;}
extern "C" void ms_plan_source_changed(unsigned index,uint16_t before,uint16_t after){if(index<381*64&&before!=after)++source_serials[index/64];}
// The Neo Geo horizontal shrink order, transcribed from neogeorecomp video.c.
static const uint16_t zoom_masks[16] = {
    0x0100,0x0110,0x1110,0x1114,0x5114,0x5154,0x5554,0x5555,
    0x5755,0x575d,0xd75d,0xd7dd,0xf7dd,0xf7df,0xffdf,0xffff
};
extern "C" uint16_t ms_zoom_mask(unsigned width) { return width>=1&&width<=16?zoom_masks[width-1]:0; }
static void fail(const char* message) {
    if(active && !active->failed) { active->failed=1;ms_video_fault(message); }
}
extern "C" void ms_plan_begin(MsVideoPlan* plan) {
    active=plan;
    plan->strip_count=plan->palette_count=0;plan->failed=0;
    std::memset(plan->first,255,sizeof plan->first);std::memset(plan->last,255,sizeof plan->last);
    std::memset(plan->palette_ids,255,sizeof plan->palette_ids);
    for(unsigned i=0;i<381;++i)plan->roots[i]=uint16_t(i);
    ++plan->capture_serial;std::memset(plan->fix_dirty,0,sizeof plan->fix_dirty);
    std::memcpy(plan->owners,owners,sizeof owners);std::memcpy(plan->writers,writers,sizeof writers);
    ++frames;
}
extern "C" void ms_plan_component(unsigned sprite,unsigned root) {
    if(active&&sprite<381&&root<=sprite)active->roots[sprite]=uint16_t(root);
}
extern "C" void ms_plan_vram_origin(unsigned sprite,uint32_t pc,uint32_t owner) {
    if(sprite<381){owners[sprite]=owner;writers[sprite]=pc;}
}
extern "C" void ms_plan_origins_refresh(void) {
    if(active){std::memcpy(active->owners,owners,sizeof owners);std::memcpy(active->writers,writers,sizeof writers);}
}
extern "C" uint32_t ms_plan_palette_serial(unsigned bank,unsigned index){return serials[(bank&1)*256+((index>>4)&255)];}
extern "C" void ms_plan_palette_serial_set(unsigned bank,unsigned index,uint32_t serial){serials[(bank&1)*256+((index>>4)&255)]=serial;}
extern "C" void ms_plan_palette_changed(unsigned bank,unsigned index,uint16_t before,uint16_t after) {
    if(before!=after) ++serials[(bank&1)*256+((index>>4)&255)];
}
static uint16_t palette(unsigned bank,unsigned number,const uint32_t* pens) {
    unsigned key=(bank&1)*256+(number&255);
    if(active->palette_ids[key]!=MS_PLAN_NONE && active->palette_serials[key]==serials[key])
        return active->palette_ids[key];
    if(active->palette_count>=MS_PLAN_PALETTES) { fail("VIDEO PALETTE CAPACITY");return 0; }
    uint16_t id=active->palette_count++;
    std::memcpy(active->palettes[id],pens+number*16,64);
    active->palettes[id][0]=0; // pen zero is transparent regardless of palette RAM
    active->palette_ids[key]=id;active->palette_serials[key]=serials[key];
    if(active->palette_count>peak_palettes) peak_palettes=active->palette_count;
    return id;
}
extern "C" void ms_plan_sprite(unsigned line,unsigned sprite,unsigned x,unsigned width,
    uint32_t tile,unsigned row,unsigned flip,unsigned bank,unsigned number,const uint32_t* pens) {
    if(!active || active->failed) return;
    if(line>=224 || sprite>=381 || !width || width>16) { fail("VIDEO SPRITE GEOMETRY");return; }
    uint16_t pal=palette(bank,number,pens);
    int px=x>496?int(x)-512:int(x);
    uint16_t at=active->last[sprite];
    if(at==MS_PLAN_NONE || active->strips[at].x!=px || active->strips[at].width!=width ||
        active->strips[at].height==64 ||
        unsigned(active->strips[at].y+active->strips[at].height)!=line) {
        if(active->strip_count>=MS_PLAN_STRIPS) { fail("VIDEO STRIP CAPACITY");return; }
        uint16_t next=active->strip_count++;
        if(at==MS_PLAN_NONE) active->first[sprite]=next;
        else active->strips[at].next=next;
        active->last[sprite]=next;at=next;
        auto& out=active->strips[at];out.next=MS_PLAN_NONE;out.palette=pal;
        out.x=int16_t(px);out.y=uint8_t(line);out.width=uint8_t(width);out.height=0;
        if(active->strip_count>peak_strips) peak_strips=active->strip_count;
    }
    auto& out=active->strips[at];
    out.row_palettes[out.height]=pal;
    out.rows[out.height++]=(tile&0x1ffff)|(row<<17)|((flip&1u)<<21)|((flip&2u)<<21);
}
// Пакет строк одного спрайта подряд (line, line+1, ...): то же, что count
// вызовов ms_plan_sprite, но палитра ищется только при смене номера, а
// продолжение полосы проверяется без повторного разбора аргументов.
extern "C" void ms_plan_sprite_rows(unsigned line,unsigned count,unsigned sprite,unsigned x,unsigned width,
    const uint32_t* rows,const uint8_t* numbers,unsigned bank,const uint32_t* pens) {
    if(!active || active->failed || !count) return;
    if(line+count>224 || sprite>=381 || !width || width>16) { fail("VIDEO SPRITE GEOMETRY");return; }
    int px=x>496?int(x)-512:int(x);
    unsigned number=256;uint16_t pal=0;
    for(unsigned i=0;i<count;++i,++line) {
        if(numbers[i]!=number){number=numbers[i];pal=palette(bank,number,pens);if(active->failed)return;}
        uint16_t at=active->last[sprite];
        if(at==MS_PLAN_NONE || active->strips[at].x!=px || active->strips[at].width!=width ||
            active->strips[at].height==64 || unsigned(active->strips[at].y+active->strips[at].height)!=line) {
            if(active->strip_count>=MS_PLAN_STRIPS) { fail("VIDEO STRIP CAPACITY");return; }
            uint16_t next=active->strip_count++;
            if(at==MS_PLAN_NONE) active->first[sprite]=next;
            else active->strips[at].next=next;
            active->last[sprite]=next;at=next;
            auto& out=active->strips[at];out.next=MS_PLAN_NONE;out.palette=pal;
            out.x=int16_t(px);out.y=uint8_t(line);out.width=uint8_t(width);out.height=0;
            if(active->strip_count>peak_strips) peak_strips=active->strip_count;
        }
        auto& out=active->strips[at];
        out.row_palettes[out.height]=pal;out.rows[out.height++]=rows[i];
    }
}
extern "C" void ms_plan_fix(unsigned line,int bios,unsigned bank,const uint32_t* pens,const uint16_t* vram) {
    if(!active || active->failed) return;
    if(line>=224) { fail("VIDEO FIX LINE");return; }
    // Запись вместе со сравнением: изменившаяся строка отмечается в fix_dirty.
    auto& out=active->fix[line];bool changed=out.bios!=uint8_t(bool(bios));out.bios=bool(bios);
    for(unsigned col=0;col<40;++col){uint16_t c=vram[0x7000+(col<<5)+((line+16)>>3)];changed|=out.cells[col]!=c;out.cells[col]=c;}
    for(unsigned pal=0;pal<16;++pal){uint16_t id=palette(bank,pal,pens);changed|=out.palettes[pal]!=id;out.palettes[pal]=id;}
    if(changed)active->fix_dirty[line>>5]|=1u<<(line&31);
}
extern "C" void ms_plan_backdrop(unsigned line,uint32_t color) {
    if(active && line<224) active->backdrop[line]=color;
}
extern "C" void ms_plan_metrics(uint32_t* f,uint32_t* s,uint32_t* p) {
    *f=frames;*s=peak_strips;*p=peak_palettes;
}
#ifndef NG_TARGET
extern "C" MsVideoPlan* ms_shadow_plan(void) { static MsVideoPlan plan;return &plan; }
extern "C" void ms_plan_verify_line(unsigned line,const uint32_t* expected,
    const uint8_t* sprites,const uint8_t* cart_fix,const uint8_t* bios_fix) {
    uint32_t row[320];for(auto& p:row) p=active->backdrop[line];
    for(unsigned sprite=0;sprite<381;++sprite) {
        for(uint16_t at=active->first[sprite];at!=MS_PLAN_NONE;at=active->strips[at].next) {
            const auto& strip=active->strips[at];
            if(line<strip.y || line>=strip.y+strip.height) continue;
            uint32_t code=strip.rows[line-strip.y];
            const uint8_t* pixels=sprites+(code&0x1ffff)*256+((code>>17)&15)*16;
            unsigned mask=ms_zoom_mask(strip.width);int x=strip.x;
            for(unsigned i=0;i<16;++i) if(mask&(1u<<i)) {
                unsigned pen=pixels[(code&(1u<<21))?15-i:i];
                if(pen && x>=0 && x<320) row[x]=active->palettes[strip.row_palettes[line-strip.y]][pen];
                ++x;
            }
        }
    }
    const auto& fix=active->fix[line];const uint8_t* glyphs=fix.bios?bios_fix:cart_fix;
    for(unsigned col=0;col<40;++col) {
        unsigned cell=fix.cells[col];
        const uint8_t* pixels=glyphs+(cell&4095)*64+((line+16)&7)*8;
        for(unsigned x=0;x<8;++x) if(pixels[x]) row[col*8+x]=active->palettes[fix.palettes[cell>>12]][pixels[x]];
    }
    if(std::memcmp(row,expected,sizeof row)) {
        for(unsigned x=0;x<320;++x) if(row[x]!=expected[x]) {
            std::fprintf(stderr,"plan difference line %u x %u: %08x / %08x\n",line,x,row[x],expected[x]);
            break;
        }
        fail("PLAN / ORIGINAL PIXELS DIFFER");
    }
}
#endif
