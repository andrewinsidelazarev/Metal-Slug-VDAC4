// SPDX-License-Identifier: MIT
#pragma once
#include "ft_video.h"
#include "packed_bank_index.h"
namespace mslug {
// Logical background/sprite/panel sources. All descriptors are read once;
// resolving a resource during a frame never calls the file reader.
class ObjectAssets {
public:
    struct Source {uint32_t key[4];uint16_t first,count,width,height;};
    struct Part {
        uint32_t offset,bounds,opaque;uint16_t bytes;uint8_t palette,phases;
        unsigned x()const{return bounds&31;}
        unsigned y()const{return (bounds>>5)&1023;}
        unsigned width()const{return ((bounds>>15)&31)+1;}
        unsigned height()const{return ((bounds>>20)&1023)+1;}
        bool solid()const{return opaque&(1u<<30);}
        unsigned solid_x()const{return opaque&31;}
        unsigned solid_y()const{return (opaque>>5)&1023;}
        unsigned solid_width()const{return ((opaque>>15)&31)+1;}
        unsigned solid_height()const{return ((opaque>>20)&1023)+1;}
    };
    static_assert(sizeof(Source)==24&&sizeof(Part)==16,"Object DMA metadata ABI");
    ~ObjectAssets();
    bool start(AssetReader reader,VideoIo io,uint32_t base,unsigned bytes);
    const Source* find(const uint32_t* key)const;
    unsigned lookup_hits()const{return lookup_hits_;}
    unsigned lookup_searches()const{return lookup_searches_;}
    // Меняется при каждом start()/close(): указатели Source из прежнего каталога недействительны.
    unsigned generation()const{return generation_;}
    const Part& part(unsigned i)const{return parts_[i/chunk][i%chunk];}
    const Part& font(unsigned bank,unsigned glyph)const{return part(font_[bank]+glyph/64);}
    bool font_empty(unsigned bank,unsigned glyph)const{return (font_empty_[bank*512+glyph/8]>>(glyph&7))&1;}
    uint32_t font_page_offset(unsigned bank,unsigned page)const{return font_variants_[bank]+page*32768u;}
    unsigned count()const{return count_;}
    unsigned metadata_bytes()const{return count_*sizeof(Source)+part_count_*sizeof(Part)+(tiles_?32768:0);}
    uint32_t base()const{return base_;}
    const char* error()const{return error_;}
    struct Range {uint32_t file;unsigned bytes,offset;};
    bool range(uint32_t offset,unsigned bytes,Range&)const;
    // Split banks of the packed index load as 8 KiB RAM_G banks; the rest as 32 KiB.
    void set_split_banks(const PackedBankIndex* index){split_=index;}
    bool universal()const{return tiles_!=nullptr;}
    bool tile(unsigned code,Range&,bool& nonempty)const;
private:
    static constexpr unsigned chunk=1024,blocks=64;
    Source* sources_[blocks]{};Part* parts_[blocks]{};
    uint8_t font_empty_[1024]{};
    uint8_t* tiles_=nullptr;
    // Codes per row of the tile table: 128 (MSOBJDM4, a 32 KiB bank per row) or 32 (MSOBJDM5, an 8 KiB block per
    // row: tiles drawn together are re-laid into the same 16 KiB RAM_G unit).
    unsigned tile_shift_=7;
    // A frame can alternate several immutable source keys in the same bucket.
    struct Lookup {uint32_t key[4]{};const Source* value=nullptr;};
    struct LookupSet {Lookup entries[4];uint8_t next=0,count=0;};
    mutable LookupSet lookup_[32]{};
    void clear_lookup();
    uint16_t key_ranges_[257]{};
    mutable unsigned lookup_hits_=0,lookup_searches_=0;
    unsigned generation_=0;
    uint32_t font_variants_[2]{};
    VideoIo io_{};unsigned count_=0,part_count_=0,font_[2]{};uint32_t base_=0,data_at_=0,length_=0,bank_shift_=0;
    const PackedBankIndex* split_=nullptr;
    const char* error_="OBJECT ASSETS NOT OPEN";
    const Source& source(unsigned i)const{return sources_[i/chunk][i%chunk];}
    bool fail(const char* text){error_=text;return false;}
    void close();
};
}
