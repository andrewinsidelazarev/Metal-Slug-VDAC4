// SPDX-License-Identifier: MIT
#include "ft_texture_cache.h"
#include <cstring>
namespace mslug {
uint32_t FtTextureCache::hash(const void* key,unsigned bytes) {
    // Ключи — уже перемешанные слова: достаточно смешать их по словам.
    uint32_t h=2166136261u;auto* p=static_cast<const uint8_t*>(key);
    unsigned i=0;
    for(;i+4<=bytes;i+=4){uint32_t w;std::memcpy(&w,p+i,4);h=(h^w)*16777619u;h^=h>>15;}
    for(;i<bytes;++i)h=(h^p[i])*16777619u;
    return h;
}
void FtTextureCache::reset() {
    for(auto& bank:entries_)for(auto& entry:bank)entry=Entry{};
    std::memset(heads_,255,sizeof heads_);std::memset(owners_,255,sizeof owners_);
    std::memset(hand_,0,sizeof hand_);epoch_=submitted_=0;touched_count_=0;bank_=0;
    std::memset(free_slots_,255,sizeof free_slots_);oldest_=newest_=none;
}
void FtTextureCache::submitted(){if(shared_){++submitted_;for(unsigned i=0;i<touched_count_;++i)entry(touched_[i]).visible=submitted_;}}
void FtTextureCache::clear_bank(unsigned bank){
    if(shared_){for(unsigned i=0;i<banks*slots;++i){auto& e=entry(i);if(e.key_size&&(!e.visible||submitted_-e.visible>=2))shared_erase(i);}return;}
    if(bank>=banks)return;
    for(auto& entry:entries_[bank])entry=Entry{};
    std::memset(heads_[bank],255,sizeof heads_[bank]);std::memset(owners_[bank],255,sizeof owners_[bank]);hand_[bank]=0;
}
void FtTextureCache::begin(unsigned bank,unsigned reserved_bytes) {
    bank_=bank;++epoch_;touched_count_=0;
    if(shared_){
        for(unsigned p=0;p<banks*pages;++p)if(owner(p)==temporary)owner(p)=none;
        unsigned reserved=(reserved_bytes+page_bytes-1)/page_bytes;
        for(unsigned b=0;b<banks;++b)for(unsigned p=b*pages;p<b*pages+reserved;++p)owner(p)=temporary;
        // The SPG artwork occupies bank zero until two game swaps retire it.
        if(submitted_<2)for(unsigned p=0;p<pages;++p)owner(p)=temporary;
        return;
    }
    for(auto& owner:owners_[bank_])if(owner==temporary)owner=none;
    unsigned reserved=(reserved_bytes+page_bytes-1)/page_bytes;
    for(unsigned p=0;p<reserved;++p){uint16_t owner=owners_[bank_][p];if(owner<slots)erase(owner);owners_[bank_][p]=temporary;}
}
bool FtTextureCache::find(const void* key,unsigned bytes,Texture& result) {
    if(shared_)return shared_find(key,bytes,result);
    if(!bytes||bytes>key_bytes)return false;
    uint32_t h=hash(key,bytes);
    for(uint16_t i=heads_[bank_][h&511];i!=none;i=entries_[bank_][i].next) {
        auto& e=entries_[bank_][i];
        if(e.hash==h&&e.key_size==bytes&&!std::memcmp(e.key,key,bytes)) {e.epoch=epoch_;result=e.texture;return true;}
    }
    return false;
}
bool FtTextureCache::find_elsewhere(const void* key,unsigned bytes,Texture& result) const {
    if(shared_)return false;
    if(!bytes||bytes>key_bytes)return false;
    uint32_t h=hash(key,bytes);
    for(unsigned bank=0;bank<banks;++bank)if(bank!=bank_)
        for(uint16_t i=heads_[bank][h&511];i!=none;i=entries_[bank][i].next) {
            const auto& e=entries_[bank][i];
            if(e.hash==h&&e.key_size==bytes&&!std::memcmp(e.key,key,bytes)){result=e.texture;return true;}
        }
    return false;
}
void FtTextureCache::erase(unsigned i) {
    auto& e=entries_[bank_][i];if(!e.key_size)return;
    uint16_t* link=&heads_[bank_][e.hash&511];
    while(*link!=none&&*link!=i)link=&entries_[bank_][*link].next;
    if(*link==i)*link=e.next;
    for(unsigned p=e.page;p<e.page+e.count;++p)if(owners_[bank_][p]==i)owners_[bank_][p]=none;
    e.key_size=0;e.next=none;
}
bool FtTextureCache::store(const void* key,unsigned bytes,unsigned palette_bytes,unsigned pixel_bytes,unsigned bright,Texture& result,uint32_t geometry,unsigned format,const uint8_t* band) {
    if(shared_)return shared_store(key,bytes,palette_bytes,pixel_bytes,bright,result,geometry,format,band);
    unsigned total=palette_bytes+pixel_bytes,need=(total+page_bytes-1)/page_bytes;
    if(need>pages||palette_bytes>65535||pixel_bytes>65535)return false;
    unsigned slot=slots;
    if(bytes&&bytes<=key_bytes)for(unsigned i=0;i<slots;++i) {
        const auto& e=entries_[bank_][i];
        if(!e.key_size){slot=i;break;}
        if(e.epoch!=epoch_&&(slot==slots||e.epoch<entries_[bank_][slot].epoch))slot=i;
    }
    unsigned page=hand_[bank_],found=pages;
    if(!need)found=0;
    for(unsigned tried=0;need&&tried<pages;++tried) {
        if(page+need>pages)page=0;
        bool pinned=false;
        for(unsigned p=page;p<page+need;++p) {
            uint16_t owner=owners_[bank_][p];
            if(owner==temporary||(owner<slots&&entries_[bank_][owner].epoch==epoch_)){pinned=true;break;}
        }
        if(!pinned){found=page;break;}
        page=(page+1)%pages;
    }
    if(found==pages)return false;
    for(unsigned p=found;p<found+need;++p) {
        uint16_t owner=owners_[bank_][p];if(owner<slots)erase(owner);
    }
    if(slot<slots)erase(slot);
    uint32_t address=bank_*0x100000+found*page_bytes;
    result={address,address+palette_bytes,uint16_t(palette_bytes),uint16_t(pixel_bytes),uint16_t(bright>65535?65535:bright),uint16_t(format),geometry};
    if(band)std::memcpy(result.band,band,sizeof result.band);
    if(slot<slots) {
        auto& e=entries_[bank_][slot];e.hash=hash(key,bytes);e.epoch=epoch_;e.key_size=uint16_t(bytes);
        std::memcpy(e.key,key,bytes);e.page=uint16_t(found);e.count=uint16_t(need);e.texture=result;
        e.next=heads_[bank_][e.hash&511];heads_[bank_][e.hash&511]=uint16_t(slot);
    }
    for(unsigned p=found;p<found+need;++p)owners_[bank_][p]=slot<slots?uint16_t(slot):temporary;
    hand_[bank_]=(found+need)%pages;
    return true;
}
bool FtTextureCache::shared_find(const void* key,unsigned bytes,Texture& result){
    if(!bytes||bytes>key_bytes)return false;
    uint32_t h=hash(key,bytes);
    for(uint16_t i=heads_[0][h&511];i!=none;i=entry(i).next){auto& e=entry(i);
        if(e.hash==h&&e.key_size==bytes&&!std::memcmp(e.key,key,bytes)){if(e.epoch!=epoch_){touched_[touched_count_++]=i;shared_unlink(i);shared_touch(i);}e.epoch=epoch_;result=e.texture;return true;}}
    return false;
}
void FtTextureCache::shared_unlink(unsigned i){auto& e=entry(i);
    if(e.older!=none)entry(e.older).newer=e.newer;else oldest_=e.newer;
    if(e.newer!=none)entry(e.newer).older=e.older;else newest_=e.older;
    e.older=e.newer=none;
}
void FtTextureCache::shared_touch(unsigned i){auto& e=entry(i);e.older=newest_;e.newer=none;
    if(newest_!=none)entry(newest_).newer=uint16_t(i);else oldest_=uint16_t(i);
    newest_=uint16_t(i);
}
void FtTextureCache::shared_erase(unsigned i){auto& e=entry(i);if(!e.key_size)return;
    shared_unlink(i);free_slots_[i/32]|=1u<<(i&31);
    uint16_t* link=&heads_[0][e.hash&511];while(*link!=none&&*link!=i)link=&entry(*link).next;if(*link==i)*link=e.next;
    for(unsigned p=e.page;p<e.page+e.count;++p)if(owner(p)==i)owner(p)=none;
    e=Entry{};
}
bool FtTextureCache::shared_store(const void* key,unsigned bytes,unsigned palette_bytes,unsigned pixel_bytes,unsigned bright,Texture& result,uint32_t geometry,unsigned format,const uint8_t* band){
    if(!bytes||bytes>key_bytes||palette_bytes>65535||pixel_bytes>65535)return false;
    unsigned need=(palette_bytes+pixel_bytes+page_bytes-1)/page_bytes,total=banks*pages,slot=banks*slots;
    // Free bitmaps avoid reading every 80-byte entry on each allocation. A
    // linked LRU supplies an eviction candidate without scanning the catalogue.
    for(unsigned word=0;word<banks*slots/32;++word)if(free_slots_[word]){
        uint32_t bits=free_slots_[word];unsigned bit=0;while(!(bits&1)){bits>>=1;++bit;}slot=word*32+bit;break;
    }
    if(slot==banks*slots)for(uint16_t i=oldest_;i!=none;i=entry(i).newer)if(!protected_entry(entry(i))){slot=i;break;}
    if(slot==banks*slots||need>total)return false;
    unsigned page=hand_[0],found=total;if(!need)found=0;
    for(unsigned tried=0;need&&tried<total;++tried){if(page+need>total)page=0;bool pinned=false;
        for(unsigned p=page;p<page+need;++p){auto o=owner(p);if(o==temporary||(o<banks*slots&&protected_entry(entry(o)))){pinned=true;break;}}
        if(!pinned){found=page;break;}page=(page+1)%total;
    }
    if(found==total)return false;
    for(unsigned p=found;p<found+need;++p){unsigned o=owner(p);if(o<banks*slots)shared_erase(o);}
    if(entry(slot).key_size)shared_erase(slot);
    uint32_t address=found*page_bytes;result={address,address+palette_bytes,uint16_t(palette_bytes),uint16_t(pixel_bytes),uint16_t(bright>65535?65535:bright),uint16_t(format),geometry};
    if(band)std::memcpy(result.band,band,sizeof result.band);
    auto& e=entry(slot);e.hash=hash(key,bytes);e.epoch=epoch_;e.key_size=uint16_t(bytes);std::memcpy(e.key,key,bytes);e.page=uint16_t(found);e.count=uint16_t(need);e.texture=result;touched_[touched_count_++]=uint16_t(slot);
    free_slots_[slot/32]&=~(1u<<(slot&31));shared_touch(slot);
    e.next=heads_[0][e.hash&511];heads_[0][e.hash&511]=uint16_t(slot);for(unsigned p=found;p<found+need;++p)owner(p)=uint16_t(slot);hand_[0]=(found+need)%total;return true;
}
}
