// SPDX-License-Identifier: MIT
#include "packed_prom.h"
#include "em_inflate.h"
#include <cstring>

namespace mslug {
namespace {
uint32_t word(const uint8_t* p){return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;}
uint32_t crc32(uint32_t crc,const uint8_t* data,unsigned bytes){
    while(bytes--){
        crc^=*data++;
        for(unsigned bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));
    }
    return crc;
}
}

PackedProm::Result PackedProm::open(AssetReader reader,uint32_t offset,unsigned bytes,uint32_t expected_crc,uint8_t* scratch,
                                  void* (*allocate)(unsigned),void (*release)(void*)){
    if(release_||!reader.read_at||!allocate||!release||!scratch||(offset&(data_at-1))||
       (bytes&(page_bytes-1))||bytes<=data_at||bytes-data_at>max_payload||bytes>UINT32_MAX-offset)
        return Result::invalid;
    const unsigned payload=bytes-data_at;
    if(!reader.read_at(reader.context,offset,scratch,data_at))return Result::invalid;
    const auto* header=scratch;
    const unsigned slab_bytes=word(header+16);
    if(std::memcmp(header,"MSPROMZ1",8)||word(header+8)!=page_bytes||word(header+12)!=page_count||
       (slab_bytes!=16384&&slab_bytes!=65536)||word(header+20)!=data_at||word(header+28))return Result::invalid;
    const unsigned count=(payload+slab_bytes-1)/slab_bytes;
    auto reject=[&](Result why){close();return why;};
    const unsigned packed=word(header+24);
    if(!packed||packed>payload||payload-packed>=page_bytes)return Result::invalid;
    unsigned end=0;
    for(unsigned n=0;n<page_count;++n){
        const auto* row=header+32+n*8;
        const unsigned at=word(row),size=word(row+4);
        if(size<8||size>page_bytes+32||at<end||at>packed||size>packed-at||
           size>slab_bytes-at%slab_bytes)return Result::invalid;
        if(at!=end&&((at&(slab_bytes-1))||at-end>=size))return Result::invalid;
        pages_[n]={at,size};end=at+size;
    }
    if(end!=packed)return Result::invalid;
    release_=release;
    for(unsigned n=0;n<count;++n){
        unsigned size=payload-n*slab_bytes;
        if(size>slab_bytes)size=slab_bytes;
        slabs_[n]=static_cast<uint8_t*>(allocate(size));
        if(!slabs_[n])return reject(Result::no_memory);
    }
    uint32_t crc=crc32(~0u,header,data_at);
    for(unsigned n=0;n<count;++n){
        unsigned size=payload-n*slab_bytes;
        if(size>slab_bytes)size=slab_bytes;
        if(!reader.read_at(reader.context,offset+data_at+n*slab_bytes,slabs_[n],size))return reject(Result::invalid);
        crc=crc32(crc,slabs_[n],size);
    }
    if(~crc!=expected_crc)return reject(Result::invalid);
    slab_bytes_=slab_bytes;resident_bytes_=packed;
    return Result::ready;
}

void PackedProm::close(){
    if(release_)for(auto*& slab:slabs_){if(slab)release_(slab);slab=nullptr;}
    release_=nullptr;resident_bytes_=slab_bytes_=0;
}

bool PackedProm::read(uint32_t address,uint8_t* out,unsigned bytes)const{
    if(!resident_bytes_||!out||bytes!=page_bytes||(address&(page_bytes-1))||address/page_bytes>=page_count)return false;
    const auto& page=pages_[address/page_bytes];
    const auto* source=slabs_[page.at/slab_bytes_]+page.at%slab_bytes_;
    return em_inflate(source,page.bytes,out,bytes)==bytes;
}
}
