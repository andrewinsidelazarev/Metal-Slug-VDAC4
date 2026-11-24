// SPDX-License-Identifier: MIT
#include "paged_rom.h"
#include <cstring>
namespace mslug {
namespace {
unsigned bits(uint8_t value){
    unsigned n=value-((value>>1)&0x55);
    n=(n&0x33)+((n>>2)&0x33);
    return (n+(n>>4))&15;
}
unsigned index16(const uint8_t* p){return unsigned(p[0])|(unsigned(p[1])<<8);}
}
bool PagedRom::pin_lines(const uint8_t* data,unsigned bytes){
    constexpr unsigned sectors=4096;
    if(bytes_!=sectors*512||!data||bytes<sectors*2)return false;
    unsigned cursor=sectors*2;
    for(unsigned i=0;i<sectors;++i){
        const unsigned entry=index16(data+i*2);
        if(entry==65535)continue;
        if(entry*8!=cursor||bytes-cursor<16)return false;
        const auto* masks=data+cursor;
        unsigned lines=0;
        for(unsigned group=0;group<8;++group){
            if(masks[8+group]!=lines)return false;
            lines+=bits(masks[group]);
        }
        if(!lines||lines*8>bytes-cursor-16)return false;
        cursor+=16+lines*8;
    }
    if(cursor!=bytes)return false;
    for(auto& line:recent_)line.tag=UINT32_MAX;
    pinned_=data;
    return true;
}
const uint8_t* PagedRom::pinned_line(uint32_t address){
    const uint32_t tag=address>>3;
    auto& line=recent_[(tag^(tag>>6))&63];
    if(line.tag!=tag){
        line.data=find_pinned_line(address);
        line.tag=tag;
    }
    return line.data?line.data+(address&7):nullptr;
}
const uint8_t* PagedRom::find_pinned_line(uint32_t address) const{
    const unsigned entry=index16(pinned_+2*(address>>9));
    if(entry==65535)return nullptr;
    const auto* masks=pinned_+entry*8;
    const unsigned group=(address>>6)&7,bit=1u<<((address>>3)&7);
    if(!(masks[group]&bit))return nullptr;
    const unsigned line=masks[8+group]+bits(masks[group]&(bit-1));
    return masks+16+line*8;
}
bool PagedRom::start(uint8_t* storage, unsigned slots, uint32_t offset, uint32_t bytes, AssetReader reader,unsigned page_shift) {
    if (page_shift<9||page_shift>14||!storage || !slots || slots > max_slots || !bytes || bytes > 0x800000 || bytes > (max_pages << page_shift) ||
        offset > UINT32_MAX - bytes || !reader.read_at) return false;
    storage_ = storage; slots_ = slots; offset_ = offset; bytes_ = bytes; reader_ = reader;
    page_shift_=page_shift;page_size_=1u<<page_shift;reads_=0;pinned_=nullptr;
    std::memset(directory_, 255, sizeof directory_); std::memset(pages_, 255, sizeof pages_);
    std::memset(used_, 0, sizeof used_); clock_ = 0; misses_.store(0,std::memory_order_relaxed); failed_ = false;
    return true;
}
void PagedRom::drop(int slot) {
    if (pages_[slot] < 0) return;
    directory_[pages_[slot]] = -1;
    if (on_evict_) on_evict_();
}
const uint8_t* PagedRom::line8(uint32_t address) {
    if (!storage_ || failed_ || (address & 7) || address + 8 > bytes_) return nullptr;
    if (pinned_) if (const auto* p = pinned_line(address)) return p;
    const int slot = directory_[address >> page_shift_];
    if (slot < 0) return nullptr;
    used_[slot] = ++clock_;
    return storage_ + (unsigned(slot) << page_shift_) + (address & (page_size_ - 1));
}
int PagedRom::victim() {
    unsigned selected = 0;
    for (unsigned i = 0; i < slots_; ++i) {
        if (pages_[i] < 0) return int(i);
        if (int32_t(used_[i] - used_[selected]) < 0) selected = i;
    }
    return int(selected);
}
uint8_t PagedRom::read8(uint32_t address) {
    if (!storage_ || failed_ || address >= bytes_) return 0xff;
    if(pinned_){if(const auto* p=pinned_line(address))return *p;}
    unsigned page = address >> page_shift_;
    int slot = directory_[page];
    if (slot < 0) {
        // Одно крупное чтение группы страниц вокруг промаха.
        unsigned group = fetch_ > 1 && group_ ? fetch_ : 1;
        unsigned first = page / group * group, total = (bytes_ + page_size_ - 1) >> page_shift_;
        if (first + group > total) group = total - first;
        uint32_t from = first << page_shift_;
        unsigned length = bytes_ - from;
        if (length > group * page_size_) length = group * page_size_;
        uint8_t* target = group > 1 ? group_ : nullptr;
        if (!target) {
            unsigned selected = unsigned(victim());
            drop(int(selected));
            pages_[selected] = -1;
            // Do not publish a cache directory entry until the entire read completes.
            if (!reader_.read_at(reader_.context, offset_ + from, storage_ + (selected << page_shift_), length)) { failed_ = true; return 0xff; }
            ++reads_; ++misses_; slot = int(selected);
            pages_[slot] = int16_t(page); directory_[page] = int16_t(slot);
        } else {
            if (!reader_.read_at(reader_.context, offset_ + from, target, length)) { failed_ = true; return 0xff; }
            ++reads_; ++misses_;
            for (unsigned k = 0; k < group; ++k) {
                unsigned p = first + k;
                if (directory_[p] >= 0) continue;
                // Страница промаха кладётся последней: соседи не вытеснят её.
                if (p == page) continue;
                int s = victim();
                drop(s);
                unsigned n = length - (k << page_shift_); if (n > page_size_) n = page_size_;
                std::memcpy(storage_ + (unsigned(s) << page_shift_), target + (k << page_shift_), n);
                pages_[s] = int16_t(p); directory_[p] = int16_t(s); used_[s] = ++clock_;
            }
            int s = victim();
            drop(s);
            unsigned k = page - first, n = length - (k << page_shift_); if (n > page_size_) n = page_size_;
            std::memcpy(storage_ + (unsigned(s) << page_shift_), target + (k << page_shift_), n);
            pages_[s] = int16_t(page); directory_[page] = int16_t(s); slot = s;
        }
    }
    used_[slot] = ++clock_;
    return storage_[(unsigned(slot) << page_shift_) + (address & (page_size_-1))];
}
uint16_t PagedRom::read16(uint32_t address){
    if(!storage_||failed_||address>=bytes_)return 0xffff;
    if(pinned_){
        if((address&7)==7){
            const uint16_t high=read8(address);
            const uint16_t low=read8(address+1);
            return failed_?0xffff:uint16_t((high<<8)|low);
        }
        if(const auto* p=pinned_line(address))return uint16_t((unsigned(p[0])<<8)|p[1]);
    }
    const unsigned within=address&(page_size_-1);
    const unsigned page=address>>page_shift_;
    int slot=directory_[page];
    if(slot>=0&&address+1<bytes_&&within+1<page_size_){
        used_[slot]=++clock_;
        const auto* data=storage_+(unsigned(slot)<<page_shift_)+within;
        return uint16_t((uint16_t(data[0])<<8)|data[1]);
    }
    uint16_t high=read8(address);
    if(failed_)return 0xffff;
    if(address+1>=bytes_)return uint16_t((high<<8)|0xff);
    if(within+1==page_size_)return uint16_t((high<<8)|read8(address+1));
    slot=directory_[page];
    return uint16_t((high<<8)|storage_[(unsigned(slot)<<page_shift_)+within+1]);
}
}
