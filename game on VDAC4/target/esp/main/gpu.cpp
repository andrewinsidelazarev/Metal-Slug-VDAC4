// SPDX-License-Identifier: MIT
#include "port.h"
#include "object_gpu.h"
#include "object_canvas.h"
namespace {
bool attached=false;
bool canvas_changed=false;
bool parked=false,park_unavailable=false,park_identified=false;
constexpr uint32_t hsize=0x302034,dlswap=0x302054;
bool write_width(uint32_t width){
    uint32_t value=~width;
    return ms_core->ft_write(hsize,&width,1)==ZM_OK&&ms_core->ft_read(hsize,&value)==ZM_OK&&value==width;
}
bool render_status(unsigned& render_state){
    uint32_t regs[2]{};
    if(ms_core->link_read(0x28,regs,2)!=ZM_OK)return false;
    render_state=(regs[0]>>24)&3;
    return (regs[0]&0x30000000)==0x30000000 && ((regs[1]>>16)&2047)==mslug::canvas::width &&
        render_state<=2;
}
bool set_dimensions(uint32_t width,uint32_t height){
    const uint32_t dimensions[]={width,height};
    const uint32_t regs[]={0x302034,0x302048};
    for(unsigned i=0;i<2;++i){
        uint32_t value=0;
        if(ms_core->ft_write(regs[i],dimensions+i,1)!=ZM_OK||
           ms_core->ft_read(regs[i],&value)!=ZM_OK||value!=dimensions[i])return false;
    }
    return true;
}
bool verify_direct_graphics(){
    // The loader still owns RAM_G bank zero. Poison a separate word over LINK
    // and check all 512 bytes delivered over Evo SPI before starting the cache.
    constexpr uint32_t scratch=ms_texture_end;
    uint8_t packet[512];
    const uint32_t file=ms_sections[MS_HQ].offset;
    if(!ms_file.read(file,packet,sizeof packet)){ms_error("GPU DMA CHECK DAT READ");return false;}
    uint32_t expected=0,actual=0;__builtin_memcpy(&expected,packet,4);
    uint32_t poison=~expected;
    if(!ms_ft_write(scratch,&poison,4)||ms_core->ft_read(scratch,&actual)!=ZM_OK||actual!=poison){ms_error("GPU DMA CHECK LINK");return false;}
    unsigned began=ms_core->millis();
    if(!ms_file.graphics(file,scratch,sizeof packet)){ms_error("GPU DMA CHECK TRANSFER");return false;}
    uint32_t status=0;
    if(ms_core->link_read(0x5c,&status,1)!=ZM_OK||(status&(1u<<25))){ms_error("RAM_G SPI QUEUE OVERFLOW");return false;}
    for(unsigned i=0;i<sizeof packet;i+=4){
        __builtin_memcpy(&expected,packet+i,4);
        if(ms_core->ft_read(scratch+i,&actual)!=ZM_OK||actual!=expected){
            ms_core->log("MS GPU DMA mismatch at=%06X expected=%08X actual=%08X",scratch+i,expected,actual);
            ms_error("GPU DMA READBACK MISMATCH");return false;
        }
    }
    ms_core->log("MS GPU DMA verified 512 bytes DAT -> Evo SPI -> RAM_G -> LINK in %u ms",ms_core->millis()-began);
    return true;
}
}
void (*ms_snapshot_done)();
bool ms_ft_attach() {
    attached=canvas_changed=parked=park_unavailable=park_identified=false;
    uint32_t state=0;
    if(!ms_core->link_read||!ms_core->link_write||ms_core->link_read(0x5c,&state,1)!=ZM_OK) return false;
    // FT_CFG bit 2 disconnects Evo SPI. Preserve the user's dithering while
    // adopting the loader's active 1024x768 display without an FT reset.
    uint32_t config=1u|(((state>>13)&1u)<<1);
    if(ms_core->link_write(0x5c,&config,1)!=ZM_OK) return false;
    attached=true;
    if(ms_core->link_read(0x5c,&state,1)!=ZM_OK||!(state&(1u<<27))||(state&(1u<<12)))return false;
    static const uint32_t registers[]={0x302000,0x302034,0x302048,0x302070};
    static const uint32_t expected[]={0x7c,1024,768,1};
    for(unsigned i=0;i<4;++i) {
        uint32_t value=0;
        if(ms_core->ft_read(registers[i],&value)!=ZM_OK||value!=expected[i]) return false;
    }
    return ms_wait_swap();
}
bool ms_game_canvas(){
    if(canvas_changed)return true;
    if(!attached||!ms_wait_swap())return false;
    canvas_changed=true; // Restore the loader mode even after a partial write.
    return set_dimensions(mslug::canvas::width,mslug::canvas::height);
}
bool ms_park_canvas(){
    if(!canvas_changed||parked||park_unavailable)return false;
    if(!park_identified){
        uint32_t id[2]{};
        // The tested SLOT1 c145 core exposes this LINK identity. Other
        // personalities may publish the same register addresses differently.
        if(ms_core->link_read(0,id,2)!=ZM_OK||id[0]!=0x56444334||id[1]!=0x0201012d){
            park_unavailable=true;return false;
        }
        park_identified=true;
    }
    unsigned state=0;
    if(!render_status(state))return false;
    // HSIZE gates new raster jobs. Scanout keeps the previously published
    // dimensions and SDRAM framebuffer as long as PCLK and timing stay active.
    parked=true;
    if(write_width(0)){
        const uint32_t began=ms_core->millis();
        do{
            ms_core->delay(1); // let the register and the return status cross clock domains
            if(!ms_running.load())return false;
            if(!render_status(state))break;
            if(state!=1)return true; // RUN has drained, IDLE/PUB cannot start another job
        }while(ms_core->millis()-began<100);
    }
    park_unavailable=true;
    if(!write_width(mslug::canvas::width)){ms_error("FT812 CANVAS RESUME");return false;}
    parked=false;
    return false;
}
bool ms_resume_canvas(){
    if(!parked)return true;
    if(!ms_wait_swap()||!write_width(mslug::canvas::width))return false;
    parked=false;
    return true;
}
bool ms_gpu_prepare() {return ms_object_prepare();}
bool ms_gpu_asset_step(void*) {return ms_object_step();}
bool ms_gpu_open() {
    if(!attached||!ms_gpu_prepare()||!verify_direct_graphics())return false;
    return ms_object_open();
}
bool ms_gpu_frame(const mslug::ObjectScene& scene,bool retry){return ms_object_frame(scene,retry);}
bool ms_gpu_presented() {return ms_object_presented();}
bool ms_gpu_pending() {return ms_object_pending();}
uint32_t ms_gpu_wait_cycles(){return ms_object_metrics().wait_cycles;}
void ms_gpu_direct_stats(unsigned& bytes,unsigned& programs){auto s=ms_object_metrics();bytes=s.dma;programs=s.programs;}
void ms_gpu_object_stats(unsigned& universal,unsigned& hud_bytes,unsigned& lookup_hits,unsigned& lookup_searches){auto s=ms_object_metrics();universal=s.universal;hud_bytes=s.hud_bytes;lookup_hits=s.lookup_hits;lookup_searches=s.lookup_searches;}
void ms_gpu_phases(uint32_t* out){ms_object_phases(out);}
void ms_gpu_stats(unsigned& uploaded,unsigned& copied,unsigned& hits,unsigned& decodes) {
    auto s=ms_object_metrics();uploaded=s.uploaded;copied=s.copied;hits=s.hits;decodes=0;
}
void ms_gpu_work(unsigned& ms,unsigned& calls,unsigned& reads,unsigned& bytes,unsigned& objects){
    auto s=ms_object_metrics();ms=s.tx_ms;calls=s.calls;reads=s.misses;bytes=s.palette;objects=s.words;
}
void ms_gpu_close() {
    ms_object_close();
    if(attached) {
        // A cancelled transition may already have overwritten the old DL's
        // textures. Install a texture-free DL before restoring the loader mode.
        bool safe=true;
        if(parked){
            const uint32_t clear[]={0x02000000,0x26000007,0},line=1;
            uint32_t busy=1;
            const auto began=ms_core->millis();
            auto wait=[&](){
                do{
                    if(ms_core->ft_read(dlswap,&busy)!=ZM_OK)return false;
                    if(!busy)return true;
                    ms_core->delay(1);
                }while(ms_core->millis()-began<200);
                return false;
            };
            safe=wait()&&ms_core->ft_write(0x300000,clear,3)==ZM_OK&&
                 ms_core->ft_write(dlswap,&line,1)==ZM_OK&&wait();
        }
        if(canvas_changed&&safe)set_dimensions(1024,768);
        canvas_changed=false;
        uint32_t state=0;
        if(ms_core->link_read(0x5c,&state,1)==ZM_OK) {
            uint32_t config=((state>>27)&1u)|(((state>>13)&1u)<<1);
            ms_core->link_write(0x5c,&config,1);
        }
        attached=false;
    }
}
