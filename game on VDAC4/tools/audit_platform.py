"""Host-only per-frame audit of video, CPU/RAM/VRAM/palette and PCM output."""
from prepare_roms import ROOT

TAIL = r'''
#include <neogeorecomp/bus.h>
static FILE* ms_audit_file;
static uint64_t ms_audit_frame, ms_audio_hash=1469598103934665603ULL;
static uint64_t ms_hash(uint64_t h,const void* data,size_t bytes) {
    const uint8_t* p=(const uint8_t*)data;
    for(size_t i=0;i<bytes;++i) h=(h^p[i])*1099511628211ULL;
    return h;
}
static void ms_close_audit(void) { if(ms_audit_file) fclose(ms_audit_file);ms_audit_file=NULL; }
bool platform_frame(const uint32_t* fb,ng_input_t* in) {
#ifdef MS_FT_HOST
    extern void ms_host_gpu(const uint32_t*);
    ms_host_gpu(fb);
#endif
    const char* path=getenv("MS_FRAME_AUDIT");
    if(fb && path && *path) {
        if(!ms_audit_file) {
            ms_audit_file=fopen(path,"w");
            if(!ms_audit_file) { perror(path);exit(2); }
            atexit(ms_close_audit);
        }
        uint64_t video=ms_hash(1469598103934665603ULL,fb,NG_SCREEN_W*NG_SCREEN_H*4);
        uint64_t state=ms_hash(1469598103934665603ULL,bus_wram(),65536);
        state=ms_hash(state,bus_backup_ram(),65536);
        state=ms_hash(state,lspc_vram,0x8800*2);
        state=ms_hash(state,CPU.d,sizeof CPU.d);state=ms_hash(state,CPU.a,sizeof CPU.a);
        uint32_t regs[]={CPU.pc,CPU.osp,ng_get_sr(),CPU.stopped,ng_irq_pending,lspc_anim_counter};
        if(getenv("MS_INPUT_TRACE") && !(ms_audit_frame%120)) {
            const uint8_t* ram=bus_wram();
            fprintf(stderr,"input-state %llu mode=%u req=%u fdb=",(unsigned long long)ms_audit_frame,ram[0xfdaf],ram[0xfdae]);
            for(unsigned i=0;i<16;++i) fprintf(stderr,"%02x",ram[0xfdb0+i]);
            fprintf(stderr,"\n");
        }
        state=ms_hash(state,regs,sizeof regs);
        for(unsigned i=0;i<4096;++i) { uint16_t color=pal_read(i*2);state=ms_hash(state,&color,2); }
        fprintf(ms_audit_file,"%llu %016llx %016llx %lld %016llx\n",
            (unsigned long long)ms_audit_frame++,(unsigned long long)video,
            (unsigned long long)state,(long long)ng_cycles,(unsigned long long)ms_audio_hash);
    }
    return ms_platform_frame_raw(fb,in);
}
void platform_audio(const int16_t* samples,size_t frames) {
    if(getenv("MS_FRAME_AUDIT")) ms_audio_hash=ms_hash(ms_audio_hash,samples,frames*4);
    ms_platform_audio_raw(samples,frames);
}
'''


def main():
    source = (ROOT / 'third_party/metalslug/neogeorecomp/src/platform.c').read_text(encoding='utf-8')
    source = source.replace('platform_frame(', 'ms_platform_frame_raw(')
    source = source.replace('platform_audio(', 'ms_platform_audio_raw(')
    out = ROOT / 'build/target_runtime';out.mkdir(exist_ok=True,parents=True)
    (out / 'audit_platform.c').write_text(source + TAIL, encoding='utf-8')


if __name__ == '__main__': main()
