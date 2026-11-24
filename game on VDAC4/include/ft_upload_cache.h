// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace mslug {
struct FtUploadIo {
    void* context;
    bool (*write)(void*,uint32_t,const uint32_t*,unsigned);
};
// Exact byte shadows for small, repeatedly uploaded RAM_G tables. This cache
// only copies prepared data; it neither decodes nor creates texture pixels.
// Eviction or a larger working set causes an ordinary full upload.
class FtUploadCache {
public:
    static constexpr unsigned page_bytes=4096,pages=8;
    bool update(FtUploadIo,uint32_t destination,const uint32_t* words,unsigned bytes,unsigned split_gap=0);
    bool update_display_list(FtUploadIo,unsigned bank,const uint32_t* words,unsigned bytes);
    unsigned bytes()const{return bytes_;}
    unsigned calls()const{return calls_;}
    unsigned hits()const{return hits_;}
private:
    bool update_pages(FtUploadIo,uint32_t address,uint32_t key,const uint32_t* words,unsigned bytes,unsigned split_gap);
    struct Page {
        alignas(4) uint32_t data[page_bytes/4];
        uint32_t address=0,used=0;unsigned valid=0;
    } page_[pages]{};
    uint32_t clock_=0;
    unsigned bytes_=0,calls_=0,hits_=0;
};
}
