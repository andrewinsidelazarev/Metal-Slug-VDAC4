// SPDX-License-Identifier: MIT
#include "native_graphics.h"
#include <cstring>
#include <cstdio>
namespace mslug {
namespace {
int compare(const uint32_t* a,const uint32_t* b){for(unsigned i=0;i<6;++i)if(a[i]!=b[i])return a[i]<b[i]?-1:1;return 0;}
void hash(const uint32_t* key,uint32_t* out){out[0]=key[2]^(key[0]*2654435761u)^(key[1]*0x85ebca6bu);out[1]=key[3]^(key[0]*0xc2b2ae35u)^(key[1]*0x9e3779b1u);}
int hashes(const uint32_t* a,const uint32_t* b){for(unsigned i=0;i<2;++i)if(a[i]!=b[i])return a[i]<b[i]?-1:1;return 0;}
uint32_t crc_step(const void* p,unsigned n,uint32_t c){auto* b=static_cast<const uint8_t*>(p);for(unsigned i=0;i<n;++i){c^=b[i];for(unsigned k=0;k<8;++k)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return c;}
uint32_t crc(const void* p,unsigned n){return ~crc_step(p,n,~0u);}
}
NativeGraphics::~NativeGraphics(){if(io_.deallocate)for(auto* p:index_)if(p)io_.deallocate(io_.context,p);}
bool NativeGraphics::fail(const char* reason,unsigned record){
    std::snprintf(error_,sizeof error_,"GPU INDEX %s R%u",reason,record);return false;
}
bool NativeGraphics::start(AssetReader reader,VideoIo io,uint32_t base,unsigned bytes){
    error_[0]=0;
    if(index_[0]||!io.allocate||!io.deallocate||!reader.read_at||bytes<4096)return fail("STATE");
    uint32_t h[16];if(!reader.read_at(reader.context,base,reinterpret_cast<uint8_t*>(h),sizeof h))return fail("HEADER READ");
    if(std::memcmp(h,"MSNGPU01",8)||h[2]!=2||h[3]!=64||!h[4]||h[4]>131072||h[5]>bytes||h[5]%4096||h[6]!=bytes||h[8]!=h[4]*16||h[9]<64+h[8]||h[9]%4096||h[9]>h[5]||h[4]*64>h[5]-h[9])return fail("HEADER FORMAT");
    struct DiskIndex {uint32_t hash[2],record,crc;};
    auto* scratch=static_cast<DiskIndex*>(io.allocate(io.context,chunk_records*sizeof(DiskIndex)));
    if(!scratch)return fail("SCRATCH MEMORY");
    Index* data[max_chunks]{};uint32_t sum=~0u,previous[2]{};bool ok=true;
    for(unsigned first=0;ok&&first<h[4];first+=chunk_records){
        unsigned count=h[4]-first;if(count>chunk_records)count=chunk_records;
        auto*& block=data[first/chunk_records];
        block=static_cast<Index*>(io.allocate(io.context,count*sizeof(Index)));
        if(!block){ok=fail("MEMORY",first);break;}
        unsigned n=count*sizeof(DiskIndex);
        if(!reader.read_at(reader.context,base+64+first*sizeof(DiskIndex),reinterpret_cast<uint8_t*>(scratch),n)){ok=fail("READ",first);break;}
        sum=crc_step(scratch,n,sum);
        for(unsigned i=0;ok&&i<count;++i){const auto& disk=scratch[i];
            if(disk.record>=h[4]||((first+i)&&hashes(previous,disk.hash)>0)){ok=fail("ORDER",first+i);break;}
            block[i]={disk.hash[0],disk.record,disk.crc};
            previous[0]=disk.hash[0];previous[1]=disk.hash[1];}
    }
    io.deallocate(io.context,scratch);
    if(ok&&~sum!=h[7]){std::snprintf(error_,sizeof error_,"GPU INDEX CRC %08X/%08X",unsigned(~sum),unsigned(h[7]));ok=false;}
    if(!ok){for(auto* p:data)if(p)io.deallocate(io.context,p);return false;}
    std::memcpy(index_,data,sizeof data);io_=io;reader_=reader;base_=base;count_=h[4];records_at_=h[9];bytes_=bytes;payload_=h[5];std::memset(cached_id_,255,sizeof cached_id_);return true;
}
const NativeGraphics::Record* NativeGraphics::find(const uint32_t* key){
    uint32_t h[2];hash(key,h);unsigned lo=0,hi=count_;while(lo<hi){unsigned m=(lo+hi)/2;if(index(m).hash<h[0])lo=m+1;else hi=m;}
    while(lo<count_&&index(lo).hash==h[0]){
        const auto& ix=index(lo++);unsigned slot=ix.record&63;auto& r=cached_[slot];
        if(cached_id_[slot]!=ix.record){
            if(!reader_.read_at(reader_.context,base_+records_at_+ix.record*64,reinterpret_cast<uint8_t*>(&r),64)||crc(&r,64)!=ix.crc)return nullptr;
            if(r.pixels>r.bytes||r.bytes>65024||(r.bytes&511)||(r.bytes?((r.offset&4095)||r.offset<payload_||r.offset>bytes_||r.bytes>bytes_-r.offset):(r.offset||r.used)))return nullptr;
            cached_id_[slot]=ix.record;
        }
        if(!compare(r.key,key))return &r; // Полный ключ обязателен и при совпадении хэша.
    }
    return nullptr;
}
}
