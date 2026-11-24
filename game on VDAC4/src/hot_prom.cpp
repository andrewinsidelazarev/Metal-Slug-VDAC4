// SPDX-License-Identifier: MIT
#include "hot_prom.h"
#include <cstring>

namespace mslug {
bool lz4_block(const uint8_t* source,unsigned source_bytes,uint8_t* out,unsigned out_bytes){
    const uint8_t* in=source;const uint8_t* const end=source+source_bytes;
    uint8_t* o=out;uint8_t* const out_end=out+out_bytes;
    auto extra=[&](unsigned& value)->bool{
        for(;;){
            if(in>=end)return false;
            const unsigned b=*in++;value+=b;
            if(b!=255)return true;
        }
    };
    while(in<end){
        const unsigned token=*in++;
        unsigned literals=token>>4;
        if(literals==15&&!extra(literals))return false;
        if(literals>unsigned(end-in)||literals>unsigned(out_end-o))return false;
        std::memcpy(o,in,literals);o+=literals;in+=literals;
        if(in>=end)break;                                   // the last sequence has no match
        if(end-in<2)return false;
        const unsigned offset=in[0]|unsigned(in[1])<<8;in+=2;
        unsigned match=(token&15)+4;
        if((token&15)==15&&!extra(match))return false;
        if(!offset||offset>unsigned(o-out)||match>unsigned(out_end-o))return false;
        const uint8_t* from=o-offset;
        if(offset>=match){std::memcpy(o,from,match);o+=match;}
        else while(match--)*o++=*from++;                   // overlapping copy repeats the pattern
    }
    return o==out_end;
}

unsigned lz4_pack(const uint8_t* source,unsigned n,uint8_t* out,unsigned cap,uint16_t* head,uint16_t* prev){
    // Greedy, hash chains of 4-byte prefixes (up to 16 candidates). As the format asks, no match
    // starts in the last 12 bytes and the last 5 bytes are literals.
    constexpr unsigned depth=16;
    std::memset(head,0,4096*sizeof *head);
    auto hash=[&](unsigned at){
        uint32_t v;std::memcpy(&v,source+at,4);
        return unsigned((v*2654435761u)>>20);
    };
    unsigned o=0;
    auto length=[&](unsigned value)->bool{
        for(;value>=255;value-=255){if(o>=cap)return false;out[o++]=255;}
        if(o>=cap)return false;
        out[o++]=uint8_t(value);return true;
    };
    auto emit=[&](unsigned from,unsigned literals,unsigned match,unsigned offset)->bool{
        if(o>=cap)return false;
        out[o++]=uint8_t((literals<15?literals:15)<<4|(match?(match-4<15?match-4:15):0));
        if(literals>=15&&!length(literals-15))return false;
        if(literals>cap-o)return false;
        std::memcpy(out+o,source+from,literals);o+=literals;
        if(!match)return true;
        if(cap-o<2)return false;
        out[o++]=uint8_t(offset);out[o++]=uint8_t(offset>>8);
        return match-4<15||length(match-4-15);
    };
    const unsigned limit=n>12?n-12:0;
    auto insert=[&](unsigned at){const unsigned h=hash(at);prev[at]=head[h];head[h]=uint16_t(at+1);};
    unsigned anchor=0,i=0;
    while(i<limit){
        const unsigned h=hash(i);
        unsigned best=0,best_at=0,candidate=head[h];
        for(unsigned d=0;candidate&&d<depth;++d){
            const unsigned j=candidate-1;
            unsigned k=0;
            while(i+k<n-5&&source[j+k]==source[i+k])++k;
            if(k>best){best=k;best_at=j;}
            candidate=prev[j];
        }
        prev[i]=head[h];head[h]=uint16_t(i+1);
        if(best>=4){
            if(!emit(anchor,i-anchor,best,i-best_at))return 0;
            for(unsigned t=i+1;t<i+best&&t<limit;++t)insert(t);
            i+=best;anchor=i;
        }else ++i;
    }
    return emit(anchor,n-anchor,0,0)?o:0;
}

bool HotProm::store(unsigned page,const uint8_t* raw,void* (*allocate)(unsigned)){
    const unsigned size=lz4_pack(raw,page_bytes,packed_,sizeof packed_,head_,prev_);
    if(!size||!lz4_block(packed_,size,page_,page_bytes)||std::memcmp(page_,raw,page_bytes))return false;
    if(!chunk_count_||chunk_used_+size>chunk_bytes){
        if(chunk_count_==max_chunks)return false;
        chunks_[chunk_count_]=static_cast<uint8_t*>(allocate(chunk_bytes));
        if(!chunks_[chunk_count_])return false;
        ++chunk_count_;chunk_used_=0;
    }
    uint8_t* at=chunks_[chunk_count_-1]+chunk_used_;
    std::memcpy(at,packed_,size);
    block_[page]=at;size_[page]=uint16_t(size);chunk_used_+=size;resident_+=size;++pages_;
    return true;
}

bool HotProm::open(AssetReader reader,uint32_t prom_offset,const uint32_t* hot_bitmap,
                   void* (*allocate)(unsigned),void (*release)(void*)){
    close();
    if(!reader.read_at||!hot_bitmap||!allocate||!release)return false;
    release_=release;
    auto* run=static_cast<uint8_t*>(allocate(run_pages*page_bytes));
    if(!run)return false;
    bool ok=true;
    for(unsigned first=0;ok&&first<page_count;){
        if(!(hot_bitmap[first/32]>>(first%32)&1)){++first;continue;}
        unsigned count=1;
        while(count<run_pages&&first+count<page_count&&(hot_bitmap[(first+count)/32]>>((first+count)%32)&1))++count;
        ok=reader.read_at(reader.context,prom_offset+first*page_bytes,run,count*page_bytes);
        for(unsigned k=0;ok&&k<count;++k)ok=store(first+k,run+k*page_bytes,allocate);
        first+=count;
    }
    release(run);
    if(!ok)close();
    return ok;
}

void HotProm::close(){
    if(release_)for(unsigned i=0;i<chunk_count_;++i)release_(chunks_[i]);
    std::memset(chunks_,0,sizeof chunks_);std::memset(block_,0,sizeof block_);std::memset(size_,0,sizeof size_);
    chunk_count_=chunk_used_=pages_=resident_=0;decoded_=0;held_=-1;
}

int HotProm::read(uint32_t address,uint8_t* out,unsigned bytes){
    const unsigned n=address/page_bytes,within=address%page_bytes;
    if(n>=page_count||!block_[n]||!out||!bytes||within+bytes>page_bytes)return 0;
    if(held_!=int(n)){
        held_=-1;++decoded_;
        if(!lz4_block(block_[n],size_[n],page_,page_bytes))return -1;
        held_=int(n);
    }
    std::memcpy(out,page_+within,bytes);
    return 1;
}
}
