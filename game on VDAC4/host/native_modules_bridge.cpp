// SPDX-License-Identifier: MIT
#include "native_module.h"
#include "native_wait.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
extern "C" {
#include <neogeorecomp/cpu.h>
#include <neogeorecomp/bus.h>
#include <neogeorecomp/neogeo.h>
void ng_bad_dispatch(uint32_t);
extern const ng_func_entry_t ng_recomp_table[]={{0,nullptr}};
extern const size_t ng_recomp_count=1; // Dispatcher owns the real module tables.
}
namespace {
MsNativeModule modules[4]{};
MsNativeApi api;
bool opened=false;
MsNativeFunc cartridge_pages[256]{},bios_pages[32]{};
const char* profile_path;
uint32_t fine_counts[6144]{};
void dump_profile(){if(profile_path){std::string path=std::string(profile_path)+".pcs";FILE* f=std::fopen(path.c_str(),"w");if(f){for(unsigned i=0;i<6144;++i)if(fine_counts[i])std::fprintf(f,"%06X %u\n",i*2,fine_counts[i]);std::fclose(f);}}}
void open() {
    profile_path=std::getenv("MS_NATIVE_PROFILE");if(profile_path)std::atexit(dump_profile);
    api={1,&ng_cpu,&ng_cycles,&ng_next_event,&ng_icount,ng_rmap,ng_wmap,
        ng_r8_slow,ng_r16_slow,ng_w8_slow,ng_w16_slow,ng_set_sr,ng_exception,ng_bad_dispatch};
    for(unsigned i=0;i<4;++i) {
        char path[]="build/native/Release/MSCODE0.dll";path[sizeof("build/native/Release/MSCODE")-1]=char('0'+i);
        HMODULE dll=LoadLibraryA(path);
        auto entry=dll?reinterpret_cast<int(*)(int,char**)>(GetProcAddress(dll,"main")):nullptr;
        const MsNativeModule* module=nullptr;
        char* args[]={nullptr,reinterpret_cast<char*>(&api),reinterpret_cast<char*>(&module)};
        if(!entry||entry(3,args)!=1||!module||module->version!=1) {std::fprintf(stderr,"Module load: %s (%lu)\n",path,GetLastError());std::abort();}
        modules[i]=*module;
        for(unsigned j=0;j<module->count;++j){const auto& e=module->entries[j];
            if(e.address<0x100000)cartridge_pages[e.address>>12]=e.function;
            else if(e.address>=0xc00000&&e.address<0xc20000)bios_pages[(e.address>>12)&31]=e.function;
        }
    }
    opened=true;
}
}
extern "C" MsNativeFunc ms_native_lookup(uint32_t pc) {
    if(!opened)open();
    if(profile_path&&pc<0x3000)++fine_counts[pc>>1];
    if(pc==0x001fe2&&ms_native_wait_ready())return ms_native_wait_run;
    if(pc<0x100000)return cartridge_pages[pc>>12];
    if(pc>=0xc00000&&pc<0xd00000)return bios_pages[(pc>>12)&31];
    if(pc>=0xc00000&&pc<0xd00000)pc=0xc00000|(pc&0x1ffff);
    pc&=0xfff000;
    for(auto& module:modules) {
        unsigned lo=0,hi=module.count;
        while(lo<hi) {unsigned mid=(lo+hi)/2;if(module.entries[mid].address<pc)lo=mid+1;else hi=mid;}
        if(lo<module.count&&module.entries[lo].address==pc)return module.entries[lo].function;
    }
    return nullptr;
}
