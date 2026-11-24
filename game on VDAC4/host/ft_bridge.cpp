// SPDX-License-Identifier: MIT
#ifdef MS_HQ_RENDER
#include "ft_hq_video.h"
#else
#include "ft_video.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include <filesystem>
#include <string>
#include <algorithm>
namespace {
struct Host {
    std::mutex mutex;
    std::vector<uint8_t> storage=std::vector<uint8_t>(192*2048),ram=std::vector<uint8_t>(3*1024*1024);
    FILE* file=nullptr;
    FILE* trace=nullptr;
    uint32_t size=0,offsets[10]={},hq_bytes=0;
    mslug::AsyncAssets* cache=nullptr;
#ifdef MS_HQ_RENDER
    mslug::FtHqVideo video;
#else
    mslug::FtVideo video;
#endif
    unsigned frame=0,front=0,older=3,write_bank=3,reads=0,read_bytes=0;
    std::filesystem::path output;
    using Range=std::pair<uint32_t,unsigned>;
    std::vector<Range> pending_resources,front_resources{{0,0x100000}},older_resources;
    struct ResourceNote {uint32_t address,bytes,kinds;};
    std::vector<ResourceNote> resource_notes;unsigned category_id=4;
    static void frame_begin(void* p){auto& h=*static_cast<Host*>(p);h.pending_resources.clear();h.resource_notes.clear();h.category_id=4;}
    static void category(void* p,unsigned id){static_cast<Host*>(p)->category_id=id;}
    static void resource(void* p,uint32_t at,unsigned bytes){auto& h=*static_cast<Host*>(p);Range r{at,bytes};if(std::find(h.pending_resources.begin(),h.pending_resources.end(),r)==h.pending_resources.end())h.pending_resources.push_back(r);
        for(auto& n:h.resource_notes)if(n.address==at&&n.bytes==bytes){n.kinds|=1u<<h.category_id;return;}
        h.resource_notes.push_back({at,bytes,1u<<h.category_id});}
    static void lock(void* p) {static_cast<Host*>(p)->mutex.lock();}
    static void unlock(void* p) {static_cast<Host*>(p)->mutex.unlock();}
    static bool read(void* p,uint32_t offset,uint8_t* out,unsigned bytes) {
        auto& h=*static_cast<Host*>(p);
        if(offset>h.size || bytes>h.size-offset) return false;
        ++h.reads;h.read_bytes+=bytes;
        if(h.trace){uint32_t row[]={h.frame,offset,bytes};if(std::fwrite(row,sizeof row,1,h.trace)!=1)std::abort();std::fflush(h.trace);}
        return !std::fseek(h.file,long(offset),SEEK_SET)&&std::fread(out,1,bytes,h.file)==bytes;
    }
    static mslug::AssetFrame begin(void* p) {return static_cast<Host*>(p)->cache->begin_frame();}
    static mslug::AssetStatus request(void* p,mslug::AssetFrame f,uint32_t b) {return static_cast<Host*>(p)->cache->request(f,b);}
    static mslug::AssetStatus status(void* p,mslug::AssetFrame f) {return static_cast<Host*>(p)->cache->status(f);}
    static const uint8_t* view(void* p,mslug::AssetFrame f,uint32_t b) {return static_cast<Host*>(p)->cache->view(f,b);}
    static void release(void* p,mslug::AssetFrame f) {if(!static_cast<Host*>(p)->cache->release_frame(f)) std::abort();}
    static bool upload(void* p,uint32_t address,const void* data,unsigned bytes) {
        auto& h=*static_cast<Host*>(p);unsigned bank=address/0x100000;
        bool conflict=address>h.ram.size()||bytes>h.ram.size()-address;
#ifdef MS_HQ_RENDER
        for(const auto* ranges:{&h.pending_resources,&h.front_resources,&h.older_resources})for(auto r:*ranges)if(address<r.first+r.second&&r.first<address+bytes)conflict=true;
#else
        conflict|=bank==h.front||bank==h.older||bytes>0x100000-address%0x100000;
#endif
        if(conflict) {
            std::fprintf(stderr,"GPU overwrite: bank %u front %u older %u\n",bank,h.front,h.older);std::abort();
        }
        h.write_bank=bank;std::memcpy(h.ram.data()+address,data,bytes);return true;
    }
    static bool swap(void*) {return true;}
    static bool copy(void* p,uint32_t to,uint32_t from,unsigned bytes) {
        auto& h=*static_cast<Host*>(p);return upload(p,to,h.ram.data()+from,bytes);
    }
    static void write(const std::filesystem::path& path,const void* data,unsigned bytes) {
        FILE* file=std::fopen(path.string().c_str(),"wb");
        if(!file || std::fwrite(data,1,bytes,file)!=bytes) std::abort();std::fclose(file);
    }
    static bool capture(unsigned frame){
        const char* p=std::getenv("MS_GPU_CAPTURE");
        while(p&&*p){char* end=nullptr;unsigned value=unsigned(std::strtoul(p,&end,10));if(end==p)std::abort();if(value==frame)return true;if(*end&&*end!=',')std::abort();p=*end?end+1:nullptr;}
        return false;
    }
    static bool present(void* p,const uint32_t* dl,unsigned words) {
        auto& h=*static_cast<Host*>(p);
        for(unsigned i=0;i<words;++i)if(dl[i]>>24==1){h.write_bank=(dl[i]&0x3fffff)/0x100000;break;}
        if(!std::getenv("MS_GPU_SEQUENCE")||capture(h.frame)) {
            auto prefix=h.output/("frame-"+std::to_string(h.frame));
            write(prefix.string()+".ramg",h.ram.data(),unsigned(h.ram.size()));
            write(prefix.string()+".dl",dl,words*4);
            write(prefix.string()+".resources",h.resource_notes.data(),unsigned(h.resource_notes.size()*sizeof(ResourceNote)));
        }
        h.older=h.front;h.front=h.write_bank;
        h.older_resources=h.front_resources;h.front_resources=h.pending_resources;
        return true;
    }
    static bool present_scene(void* p,const mslug::VideoPart* parts,unsigned count){
        auto& h=*static_cast<Host*>(p);std::vector<uint32_t> dl;
        for(unsigned i=0;i<count;++i){const auto& a=parts[i];
            if(a.source){dl.push_back(0x2b000000u|(uint32_t(a.x_q4)&0x1ffff));dl.push_back(0x2c000000u|(uint32_t(a.y_q4)&0x1ffff));
                const auto* program=reinterpret_cast<const uint32_t*>(h.ram.data()+a.source);
                for(unsigned j=0;j<a.words;++j){uint32_t w=program[j];if((w&0xc0000000)==0x40000000){int x=int((w>>15)&32767),y=int(w&32767);if(x&16384)x-=32768;if(y&16384)y-=32768;
                    x+=a.x_q4;y+=a.y_q4;if(x<-16384||x>16383||y<-16384||y>16383){std::fprintf(stderr,"SLOT1 translated vertex wraps at frame %u\n",h.frame);std::abort();}
                    w=0x40000000u|((uint32_t(x)&32767)<<15)|(uint32_t(y)&32767);}
                    if(w!=a.data[j]){std::fprintf(stderr,"Cached SLOT1 object differs at frame %u, word %u\n",h.frame,j);std::abort();}}
                dl.insert(dl.end(),program,program+a.words);}
            else dl.insert(dl.end(),a.data,a.data+a.words);
        }
        dl.insert(dl.end(),{0x2b000000,0x2c000000,0});if(dl.size()>2048)std::abort();return present(p,dl.data(),unsigned(dl.size()));
    }
    static void pump(void* p) {auto& h=*static_cast<Host*>(p);
#ifdef MS_HQ_RENDER
        if(h.video.asset_step())return;
#endif
        if(!h.cache->worker_step())std::abort();}
    static void service(void*) {}
    static bool alive(void*) {return true;}
    static uint32_t u32(const uint8_t* p) {return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;}
    Host() {
        const char* dir=std::getenv("MS_GPU_DUMP");output=dir?dir:"build/gpu-host";
        std::filesystem::create_directories(output);
        const char* data=std::getenv("MS_GPU_DAT");file=std::fopen(data?data:"build/assets/MSLUG.DAT","rb");if(!file) std::abort();
        if(const char* path=std::getenv("MS_GPU_IO_TRACE")){trace=std::fopen(path,"wb");if(!trace)std::abort();}
        std::fseek(file,0,SEEK_END);size=uint32_t(std::ftell(file));std::rewind(file);
        uint8_t header[2048];if(std::fread(header,1,sizeof header,file)!=sizeof header) std::abort();
        for(unsigned i=0;i<10;++i) offsets[i]=u32(header+64+i*32+16);
        hq_bytes=u32(header+64+9*32+20);
        unsigned blocks=192,burst=8;
        if(const char* n=std::getenv("MS_GPU_BLOCKS"))blocks=std::strtoul(n,nullptr,10);
        if(const char* n=std::getenv("MS_GPU_BURST"))burst=std::strtoul(n,nullptr,10);
        cache=new mslug::AsyncAssets(storage.data(),blocks,size,{this,lock,unlock},{this,read},burst);
        mslug::VideoAssets assets{this,begin,request,status,view,release};
        mslug::VideoIo io{this,upload,swap,present,pump,service,alive,nullptr,copy,swap};
#ifdef MS_HQ_RENDER
        io.present_scene=present_scene;
        io.frame_begin=frame_begin;io.resource=resource;
        io.category=category;
        if(!video.start(io,assets,{this,read},offsets[9],hq_bytes)){std::fprintf(stderr,"HQ start: %s\n",video.error());std::abort();}
        if(const char* format=std::getenv("MS_GPU_PALETTE_FORMAT"))video.palette_format(std::strtoul(format,nullptr,10));
#else
        if(!video.start(io,assets,offsets[7],offsets[2],offsets[3])) std::abort();
#endif
    }
};
Host* host;
unsigned number;
unsigned peak;
}
extern "C" void ms_host_gpu(const uint32_t* fb) {
    if(!fb) return;
    ++number;
    const auto* plan=ms_shadow_plan();
    if(const char* components=std::getenv("MS_COMPONENT_DUMP")) {
        if(number==950||number==1500||number==2000||number==3000||number==12000) {
            std::filesystem::create_directories(components);auto prefix=std::filesystem::path(components)/("frame-"+std::to_string(number));
            Host::write(prefix.string()+".plan",plan,sizeof *plan);Host::write(prefix.string()+".argb",fb,320*224*4);
        }
        return;
    }
    bool new_peak=plan->strip_count>peak; if(new_peak)peak=plan->strip_count;
    unsigned start=0,end=0;const char* sequence=std::getenv("MS_GPU_SEQUENCE");
    if(sequence) {if(std::sscanf(sequence,"%u:%u",&start,&end)!=2||end<start)std::abort();if(number<start||number>end)return;}
    else if(!(new_peak&&std::getenv("MS_GPU_PEAK_CHECK"))&&number!=256 && number!=257 && number!=720 && number!=950 && number!=1500 && number!=2000 && number!=3000 && number!=12000) return;
    if(const char* stride=std::getenv("MS_GPU_STRIDE")){unsigned n=std::strtoul(stride,nullptr,10);if(!n)std::abort();if((number-start)%n)return;}
    if(!host) host=new Host;
    unsigned before_reads=host->reads,before_bytes=host->read_bytes;
    host->frame=number;
    if(!host->video.frame(*plan)) {std::fprintf(stderr,"GPU frame %u: %s\n",number,host->video.error());std::abort();}
    unsigned uploads=host->video.bytes(),copies=host->video.copy_bytes(),hits=host->video.cache_hits();
    if(std::getenv("MS_GPU_REPEAT_CHECK")) {
        for(unsigned repeat=0;repeat<3;++repeat)if(!host->video.frame(*plan))std::abort();
        if(host->video.bytes()){std::fprintf(stderr,"Static GPU atlas was re-uploaded: %u bytes\n",host->video.bytes());std::abort();}
        std::fprintf(stderr,"[atlas] frame %u retained hits=%u bytes=0\n",number,host->video.cache_hits());
    }
    if(sequence) {
        unsigned decodes=0;
#ifdef MS_HQ_RENDER
        decodes=host->video.hq_decodes();
#endif
        std::fprintf(stderr,"[sequence] frame=%u reads=%u SDbytes=%u upload=%u copy=%u decodes=%u words=%u\n",number,
            host->reads-before_reads,host->read_bytes-before_bytes,uploads,copies,decodes,host->video.words());
    }else {
        auto prefix=host->output/("frame-"+std::to_string(number));Host::write(prefix.string()+".argb",fb,320*224*4);
    }
    std::fprintf(stderr,"[gpu] frame %u strips %u words %u upload %u SLOT1copy %u hits %u SD blocks %u\n",number,plan->strip_count,
                 host->video.words(),uploads,copies,hits,host->reads);
}
