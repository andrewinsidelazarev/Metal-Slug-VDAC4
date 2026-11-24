// SPDX-License-Identifier: MIT
#include "hq_assets.h"
#include "em_inflate.h"
#include <cstring>
#ifndef NG_TARGET
#include <cstdlib>
#endif
namespace mslug {
namespace {
unsigned u16(const uint8_t* p){return p[0]|unsigned(p[1])<<8;}
uint32_t u32(const uint8_t* p){return u16(p)|(uint32_t(u16(p+2))<<16);}
uint32_t crc32(const uint8_t* p,unsigned n){uint32_t c=~0u;for(unsigned i=0;i<n;++i){c^=p[i];for(unsigned b=0;b<8;++b)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return ~c;}
unsigned index(unsigned set,unsigned code){return (set?131072+(set-1)*4096:0)+code;}
#ifndef NG_TARGET
void* host_allocate(void*,unsigned n){return std::malloc(n);}
void host_free(void*,void* p){std::free(p);}
#endif
}
HqAssets::~HqAssets(){for(unsigned i=0;i<slots;++i)if(atlases_[i].data)erase(i);}
bool HqAssets::start(AssetReader reader,VideoAssets,VideoIo io,uint32_t offset,uint32_t bytes) {
    for(unsigned i=0;i<slots;++i)if(atlases_[i].data)erase(i);
#ifndef NG_TARGET
    if(!io.allocate)io.allocate=host_allocate;
    if(!io.deallocate)io.deallocate=host_free;
#endif
    if(!io.allocate||!io.deallocate){fail("ATLAS MEMORY API");return false;}
    alignas(4) uint8_t header[2048];
    if(!reader.read_at||bytes<2048||offset>UINT32_MAX-bytes||!reader.read_at(reader.context,offset,header,sizeof header)){fail("ATLAS HEADER READ");return false;}
    if(std::memcmp(header,"MSHQATL2",8)||u32(header+8)!=2||u32(header+12)!=2048||u32(header+16)!=3||u32(header+20)!=1||u32(header+28)!=bytes||u32(header+32)!=16||u32(header+36)!=groups){fail("ATLAS CATALOG FORMAT");return false;}
    unsigned crc=u32(header+24);std::memset(header+24,0,4);if(crc32(header,sizeof header)!=crc){fail("ATLAS HEADER CRC");return false;}
    const char* names[]={"C4","FIXC","FIXB"};const unsigned counts[]={131072,4096,4096},starts[]={0,8192,8448};
    for(unsigned i=0;i<3;++i){const auto* r=header+64+i*32;unsigned n=i?8:16,w=i?16:32,h=i?18:35;
        if(std::strncmp(reinterpret_cast<const char*>(r),names[i],8)||u32(r+8)!=counts[i]||u32(r+12)!=starts[i]||u32(r+16)!=w||u32(r+20)!=h||u32(r+24)!=n||u32(r+28)!=n){fail("ATLAS SET FORMAT");return false;}}
    unsigned mask=u32(header+40),first=u32(header+44);
    if(mask!=2048+sizeof directory_||first<mask+sizeof blank_||first>bytes||
       !reader.read_at(reader.context,offset+2048,reinterpret_cast<uint8_t*>(directory_),sizeof directory_)||
       !reader.read_at(reader.context,offset+mask,blank_,sizeof blank_)){fail("ATLAS INDEX READ");return false;}
    if(directory_[0]!=first||directory_[groups]!=bytes){fail("ATLAS INDEX BOUNDS");return false;}
    for(unsigned g=0;g<groups;++g)if(directory_[g+1]<directory_[g]+32||directory_[g+1]-directory_[g]>65535||(directory_[g]&3)){fail("ATLAS INDEX LENGTH");return false;}
    reader_=reader;io_=io;base_=offset;bytes_=bytes;clock_=hits_=decodes_=atlas_reads_=atlas_bytes_=epoch_=atlas_clock_=resident_bytes_=0;error_="";
    for(auto& a:atlases_)a=Atlas{};
    for(auto& s:sources_)s=Source{};
    source_clock_=io_progress_=0;
    for(auto& c:cells_)c.code=~0u;
    job_=0;begin_component();return true;
}
bool HqAssets::blank(unsigned set,unsigned code) const {unsigned i=index(set,code);return blank_[i/8]&(1u<<(i&7));}
void HqAssets::begin_component(){if(job_.load(std::memory_order_acquire)==1||job_.load(std::memory_order_acquire)==2)finish();needed_count_=0;last_group_=groups;std::memset(needed_bits_,0,sizeof needed_bits_);++epoch_;}
bool HqAssets::require(unsigned set,unsigned code,unsigned use){
    if(set>2||code>=(set?4096u:131072u)){fail("ATLAS CELL BOUNDS");return false;}
    if(blank(set,code))return true;
    unsigned g=index(set,code)/16;uint16_t mask=uint16_t(1u<<(code&15));
    if(g==last_group_){needed_masks_[last_needed_]|=mask;last_use_[last_needed_]=use;return true;}
    if(needed_bits_[g/8]&(1u<<(g&7))){for(unsigned i=0;i<needed_count_;++i)if(needed_[i]==g){needed_masks_[i]|=mask;last_use_[i]=use;last_group_=g;last_needed_=i;return true;}}
    if(needed_count_==jobs){fail("ATLAS IMAGE CAPACITY");return false;}
    needed_bits_[g/8]|=1u<<(g&7);last_group_=g;last_needed_=needed_count_;needed_masks_[needed_count_]=mask;last_use_[needed_count_]=use;needed_[needed_count_++]=uint16_t(g);return true;
}
int HqAssets::find(unsigned group) const {for(unsigned i=0;i<slots;++i)if(atlases_[i].group==group)return int(i);return -1;}
void HqAssets::erase(unsigned slot){auto& a=atlases_[slot];if(a.epoch==epoch_&&a.item<needed_count_)ready_[a.item].store(-1,std::memory_order_release);if(a.data){io_.deallocate(io_.context,a.data);resident_bytes_-=a.bytes;}a=Atlas{};}
int HqAssets::allocate(unsigned group,unsigned bytes){
    if(bytes>pages*page_bytes)return -1;
    for(;;){unsigned empty=slots,victim=slots;
        for(unsigned i=0;i<slots;++i){const auto& a=atlases_[i];if(!a.data){if(empty==slots)empty=i;}
            else if((forced_||a.epoch!=epoch_||a.item>=needed_count_||last_use_[a.item]<consumer_.load(std::memory_order_acquire))&&(victim==slots||a.age<atlases_[victim].age))victim=i;}
        if(empty<slots&&resident_bytes_+bytes<=pages*page_bytes){void* data=io_.allocate(io_.context,bytes);
            if(data){atlases_[empty]={static_cast<uint8_t*>(data),uint16_t(group),0,65535,bytes,epoch_,++atlas_clock_};resident_bytes_+=bytes;return int(empty);}}
        if(victim==slots)return -1;
        erase(victim);
    }
}
int HqAssets::source(unsigned group) const{for(unsigned i=0;i<128;++i)if(sources_[i].group==group)return int(i);return -1;}
uint16_t HqAssets::source_mask(const Source* s,uint16_t cells,unsigned shift,unsigned size) const{
    uint16_t mask=0;
    for(unsigned cell=0;cell<16;++cell)if(cells&(1u<<cell)){
        unsigned from=s?s->offsets[cell]:0,n=s?s->spans[cell]:32;
        if(s&&(from<32||from>size-4||n<4||n>size-from))return 0;
        unsigned first=(shift+from)/2048,last=(shift+from+n-1)/2048;
        if(last>=16)return 0;
        for(unsigned block=first;block<=last;++block)mask|=uint16_t(1u<<block);
        if(!s)break;
    }
    return mask;
}
bool HqAssets::prefetch(){
    unsigned ranges=0;
    for(unsigned i=0;i<needed_count_;++i){ready_[i].store(-1,std::memory_order_relaxed);unsigned g=needed_[i];int at=find(g);
        if(at>=0&&(atlases_[at].mask&needed_masks_[i])==needed_masks_[i]){
            // Pin every resident group before the worker allocates anything.
            // Otherwise an early miss could evict a later cache hit in this
            // same image before the worker reached it.
            auto& a=atlases_[at];a.epoch=epoch_;a.item=uint16_t(i);a.age=++atlas_clock_;
            ready_[i].store(at,std::memory_order_relaxed);continue;
        }
        uint32_t base=base_+directory_[g];int si=source(g);
        unsigned mask=source_mask(si<0?nullptr:&sources_[si],needed_masks_[i],base&2047,directory_[g+1]-directory_[g]);
        if(si<0&&!((base&~2047u)&4095))mask|=3; // one physical Evo line, not an extra SD fill
        for(unsigned block=0;block<16&&ranges<256;){
            if(!(mask&(1u<<block))){++block;continue;}
            unsigned first=block;while(block<16&&(mask&(1u<<block)))++block;
            uint32_t at=(base&~2047u)+first*2048;unsigned bytes=(block-first)*2048;
            if(bytes>base_+bytes_-at)bytes=base_+bytes_-at;
            ranges_[ranges++]={at,bytes};
        }
    }
    if(io_.prefetch&&ranges)io_.prefetch(io_.context,ranges_,ranges);
    next_job_=staged_size_=0;current_job_=jobs;forced_=false;
    consumer_.store(0,std::memory_order_relaxed);demand_.store(-1,std::memory_order_relaxed);
    job_.store(needed_count_?1:3,std::memory_order_release);return true;
}
bool HqAssets::finish(){
    consumer_.store(~0u,std::memory_order_release);
    while(io_.alive(io_.context)&&job_.load(std::memory_order_acquire)<3)io_.pump(io_.context);
    return io_.alive(io_.context)&&job_.load(std::memory_order_acquire)==3;
}
bool HqAssets::prepare(){return prefetch()&&finish();}
int HqAssets::load(unsigned item){
    unsigned g=needed_[item];int old=find(g);uint16_t keep=needed_masks_[item];
    if(!staged_size_){
        read_mask_=0;
        if(old>=0&&(atlases_[old].mask&keep)==keep){auto& a=atlases_[old];
            a.epoch=epoch_;a.item=uint16_t(item);a.age=++atlas_clock_;
            ready_[item].store(old,std::memory_order_release);return 1;
        }else{
            staged_size_=directory_[g+1]-directory_[g];source_shift_=(base_+directory_[g])&2047;
            int si=source(g);
            if(si<0){unsigned victim=0;for(unsigned j=0;j<128;++j){if(sources_[j].group==65535){victim=j;break;}if(sources_[j].age<sources_[victim].age)victim=j;}
                staged_source_=victim;sources_[victim]=Source{};
            }else staged_source_=unsigned(si);
            auto& src=sources_[staged_source_];src.age=++source_clock_;
            if(src.group==g)std::memcpy(transfer_+source_shift_,src.offsets,32);
        }
    }
    unsigned size=staged_size_;
    if(size+source_shift_>sizeof transfer_){fail("ATLAS TRANSFER CAPACITY");return -1;}
    auto* packed=transfer_+source_shift_;
    {
        auto& src=sources_[staged_source_];
        uint16_t headers=source_mask(nullptr,keep,source_shift_,size);
        if(src.group!=g&&(read_mask_&headers)==headers){
            std::memcpy(src.offsets,packed,32);
            // Unique records are contiguous and padded to four bytes. Alias
            // offsets may point backward, so find the next strictly larger
            // offset among all cells instead of issuing a record-header read.
            for(unsigned cell=0;cell<16;++cell){unsigned from=src.offsets[cell],end=size;
                for(unsigned other=0;other<16;++other)if(src.offsets[other]>from&&src.offsets[other]<end)end=src.offsets[other];
                src.spans[cell]=from>=32&&from<=size-4?uint16_t(end-from):0;
            }
            src.group=uint16_t(g);
        }
        uint16_t needed=source_mask(src.group==g?&src:nullptr,keep,source_shift_,size);
        if(!needed){fail("ATLAS SOURCE BOUNDS");return -1;}
        unsigned missing=needed&~read_mask_;
        if(missing){unsigned first=0;while(!(missing&(1u<<first)))++first;
            unsigned end=first;while(end<16&&end<first+4&&(missing&(1u<<end)))++end;
            uint32_t at=((base_+directory_[g])&~2047u)+first*2048;unsigned bytes=(end-first)*2048;
            if(src.group!=g&&end==first+1&&!(at&4095)){++end;bytes+=2048;}
            if(bytes>base_+bytes_-at)bytes=base_+bytes_-at;
            if(!reader_.read_at(reader_.context,at,transfer_+first*2048,bytes)){fail("ATLAS OBJECT READ");return -1;}
            for(unsigned block=first;block<end;++block)read_mask_|=uint16_t(1u<<block);
            ++atlas_reads_;atlas_bytes_+=bytes;++io_progress_;return 0;
        }
        if(src.group!=g){fail("ATLAS SOURCE HEADER");return -1;}
    }
    uint16_t source[16]{},offsets[16]{};unsigned retained=32;
    for(unsigned cell=0;cell<16;++cell)if(keep&(1u<<cell)){
        unsigned from=u16(packed+cell*2);
        unsigned span=sources_[staged_source_].spans[cell];
        if(from<32||from>size-4||span<4||!u16(packed+from)||u16(packed+from)>span-4){fail("ATLAS RETAIN BOUNDS");return -1;}
        unsigned same=0;while(same<cell&&source[same]!=from)++same;
        source[cell]=uint16_t(from);
        if(same<cell)offsets[cell]=offsets[same];
        else {offsets[cell]=uint16_t(retained);retained+=(4+u16(packed+from)+3)&~3u;}
    }
    if(old>=0)erase(unsigned(old));
    int at=allocate(g,retained);
    if(at<0)return 0; // Prefetch pauses until the renderer retires a component.
    auto& a=atlases_[at];a.mask=keep;a.item=uint16_t(item);std::memcpy(a.data,offsets,sizeof offsets);
    for(unsigned cell=0;cell<16;++cell)if(source[cell]){
        unsigned from=source[cell],n=(4+u16(packed+from)+3)&~3u;
        std::memcpy(a.data+offsets[cell],packed+from,n);
    }
    ready_[item].store(at,std::memory_order_release);return 1;
}
bool HqAssets::worker_step(){
    unsigned state=job_.load(std::memory_order_acquire);if(state==0||state==2||state==4)return false;
    if(state==3&&demand_.load(std::memory_order_acquire)<0)return false;
    if(!job_.compare_exchange_strong(state,2,std::memory_order_acq_rel))return false;
    int wanted=demand_.exchange(-1,std::memory_order_acq_rel);
    if(wanted>=0){
        if(current_job_!=unsigned(wanted)){current_job_=unsigned(wanted);staged_size_=0;}
        forced_=true;
    }
    if(current_job_==jobs){
        while(next_job_<needed_count_&&ready_[next_job_].load(std::memory_order_relaxed)>=0)++next_job_;
        if(next_job_==needed_count_){job_.store(3,std::memory_order_release);return true;}
        current_job_=next_job_;forced_=false;staged_size_=0;
    }
    unsigned before=io_progress_;int result=load(current_job_);
    if(result>0){if(current_job_==next_job_)++next_job_;current_job_=jobs;forced_=false;staged_size_=0;}
    job_.store(result<0?4:(next_job_==needed_count_&&current_job_==jobs?3:1),std::memory_order_release);
    return result!=0||io_progress_!=before;
}
const uint16_t* HqAssets::cell(unsigned set,unsigned code){
    if(set>2||code>=(set?4096u:131072u))return fail("ATLAS CELL BOUNDS");
    if(blank(set,code))return empty_;
    uint32_t key=code|(set<<18);unsigned slot=0;
    for(unsigned i=0;i<16;++i){auto& c=cells_[i];if(c.code==key){c.age=++clock_;++hits_;return c.pixels;}if(c.code==~0u||c.age<cells_[slot].age)slot=i;}
    unsigned g=index(set,code)/16,item=0;
    while(item<needed_count_&&needed_[item]!=g)++item;
    if(item==needed_count_)return fail("ATLAS NOT PREPARED");
    int at=ready_[item].load(std::memory_order_acquire);
    if(at<0)demand_.store(int(item),std::memory_order_release);
    while(at<0&&io_.alive(io_.context)&&job_.load(std::memory_order_acquire)!=4){io_.pump(io_.context);at=ready_[item].load(std::memory_order_acquire);}
    if(at<0)return fail(job_.load(std::memory_order_acquire)==4?error_:"ATLAS PREFETCH CANCELLED");
    if(!(atlases_[at].mask&(1u<<(code&15))))return fail("ATLAS RECIPE NOT PREPARED");
    const auto* pack=atlases_[at].data;unsigned size=atlases_[at].bytes,record=u16(pack+(code&15)*2);
    if(record<32||record>size-4)return fail("ATLAS RECORD BOUNDS");
    unsigned packed=u16(pack+record),raw=u16(pack+record+2),expected=set?576:2240;
    if(!packed||raw!=expected||packed>size-record-4)return fail("ATLAS RECORD LENGTH");
    auto& c=cells_[slot];if(em_inflate(pack+record+4,packed,reinterpret_cast<uint8_t*>(c.pixels),raw)!=raw)return fail("ATLAS DECODE CRC");
    c.code=key;c.age=++clock_;++decodes_;return c.pixels;
}
}
