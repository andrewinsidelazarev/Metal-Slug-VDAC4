// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"

namespace mslug {
// Program ROM pages the game reads (include/prom_hot_pages.h, tools/prom_hot_pages.py), kept
// LZ4-compressed in PSRAM. At load they are read once from the PROM section of MSLUG.DAT and
// compressed here (each checked by decoding). A ROM cache miss on such a page decodes it (tens of
// thousands of instructions) instead of an SD read (~9 ms on the board). One owner calls read().
class HotProm {
public:
    static constexpr unsigned page_bytes=2048, page_count=1024, chunk_bytes=65536, max_chunks=24,
                              run_pages=16;
    // allocate/release — PSRAM; a temporary run_pages*page_bytes buffer is taken and returned.
    bool open(AssetReader reader,uint32_t prom_offset,const uint32_t* hot_bitmap,
              void* (*allocate)(unsigned),void (*release)(void*));
    void close();
    // bytes at address (inside one 2 KiB page): 1 — decoded, 0 — the page is not held here,
    // -1 — the held block is damaged.
    int read(uint32_t address,uint8_t* out,unsigned bytes);
    unsigned pages()const{return pages_;}
    unsigned resident_bytes()const{return resident_;}
    uint32_t decoded()const{return decoded_;}   // 2 KiB pages decoded (reuse of page_ not counted)
private:
    bool store(unsigned page,const uint8_t* raw,void* (*allocate)(unsigned));
    const uint8_t* block_[page_count]{};
    uint16_t size_[page_count]{};
    uint8_t* chunks_[max_chunks]{};
    unsigned chunk_count_=0,chunk_used_=0;
    void (*release_)(void*)=nullptr;
    unsigned pages_=0,resident_=0;
    uint32_t decoded_=0;
    int held_=-1;                                    // page now decoded in page_
    uint8_t page_[page_bytes]{};                     // the last decoded page: ROM cache pages of 512 bytes
                                                     // next to each other share one decode
    uint8_t packed_[page_bytes+page_bytes/255+16]{}; // compressor output (LZ4 worst case)
    uint16_t head_[4096]{},prev_[page_bytes]{};      // compressor hash chains
};
// One LZ4 block (lz4 block format, no frame) into exactly out_bytes; false on damaged data.
bool lz4_block(const uint8_t* source,unsigned source_bytes,uint8_t* out,unsigned out_bytes);
// LZ4 block of n bytes (n <= 2048) into out (capacity cap); 0 when it does not fit.
unsigned lz4_pack(const uint8_t* source,unsigned n,uint8_t* out,unsigned cap,uint16_t* head,uint16_t* prev);
}
