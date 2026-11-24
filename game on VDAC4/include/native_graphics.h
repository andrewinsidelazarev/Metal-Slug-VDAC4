// SPDX-License-Identifier: MIT
#pragma once
#include "ft_video.h"
namespace mslug {
// Неизменяемые формы P8, собранные на ПК; в RAM_G их передаёт Evo по E6.
class NativeGraphics {
public:
    struct Record {uint32_t key[6],offset,bytes,used,geometry,format,pixels;uint8_t band[16];};
    static_assert(sizeof(Record)==64,"GPU catalog record");
    ~NativeGraphics();
    bool start(AssetReader reader,VideoIo io,uint32_t base,unsigned bytes);
    const Record* find(const uint32_t* key);
    uint32_t base()const{return base_;}
    unsigned count()const{return count_;}
    unsigned index_bytes()const{return count_*sizeof(Index);}
    const char* error()const{return error_;}
private:
    // A 32-bit lookup hash is sufficient: every candidate is checked against
    // the complete 24-byte key and metadata CRC before it can be returned.
    struct Index {uint32_t hash,record,crc;};
    static constexpr unsigned chunk_records=1024,max_chunks=128;
    Index* index_[max_chunks]{};
    const Index& index(unsigned n)const{return index_[n/chunk_records][n%chunk_records];}
    VideoIo io_{};AssetReader reader_{};uint32_t base_=0,records_at_=0,bytes_=0,payload_=0;unsigned count_=0;
    Record cached_[64]{};uint32_t cached_id_[64]{};
    char error_[80]{};
    bool fail(const char* reason,unsigned record=0);
};
}
