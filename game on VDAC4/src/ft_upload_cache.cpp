// SPDX-License-Identifier: MIT
#include "ft_upload_cache.h"
#include <cstring>
namespace mslug {
bool FtUploadCache::update(FtUploadIo io,uint32_t at,const uint32_t* data,unsigned bytes,unsigned split_gap){
    if(at>0x300000||bytes>0x300000-at){bytes_=calls_=hits_=0;return false;}
    return update_pages(io,at,at,data,bytes,split_gap);
}
bool FtUploadCache::update_display_list(FtUploadIo io,unsigned bank,const uint32_t* data,unsigned bytes){
    if(bank>=2||!bytes||bytes>8192){bytes_=calls_=hits_=0;return false;}
    // SLOT1 maps the inactive physical DL bank to the same host address.
    // Shadow keys distinguish both banks from each other and all RAM_G pages.
    return update_pages(io,0x300000,0x300000+8192*bank,data,bytes,16);
}
bool FtUploadCache::update_pages(FtUploadIo io,uint32_t at,uint32_t key,const uint32_t* data,unsigned bytes,unsigned split_gap){
    bytes_=calls_=hits_=0;
    if(!io.write||!data||(at&(page_bytes-1))||(bytes&3)||(uintptr_t(data)&3))return false;
    while(bytes){unsigned n=bytes>page_bytes?page_bytes:bytes;Page* slot=nullptr;
        for(auto& p:page_)if(p.valid&&p.address==key){slot=&p;break;}
        if(!slot){slot=&page_[0];for(auto& p:page_)if(!p.valid){slot=&p;break;}else if(p.used<slot->used)slot=&p;
            slot->valid=0;slot->address=key;}
        slot->used=++clock_;
        unsigned first=0,end=n/4;
        if(slot->valid>=n){
            while(first<end&&slot->data[first]==data[first])++first;
            while(end>first&&slot->data[end-1]==data[end-1])--end;
        }
        if(first==end)++hits_;
        else{
            // A failed/partial transport must never leave a trusted shadow.
            unsigned previous=slot->valid;slot->valid=0;
            while(first<end){
                unsigned next=end,stop=end;
                if(split_gap&&previous>=n){
                    unsigned last=first;
                    for(unsigned i=first+1;i<end;++i){
                        if(data[i]==slot->data[i])continue;
                        if(i-last>split_gap){stop=last+1;next=i;break;}
                        last=i;
                    }
                }
                if(!io.write(io.context,at+first*4,data+first,stop-first))return false;
                bytes_+=(stop-first)*4;++calls_;first=next;
            }
            std::memcpy(slot->data,data,n);slot->valid=previous>n?previous:n;
        }
        data+=n/4;at+=n;key+=n;bytes-=n;
    }
    return true;
}
}
