// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>

struct SceneBankPlan {
    static constexpr unsigned header_bytes=2048,table_offset=768,limit=3,bank_bytes=32768;
    uint32_t files[limit]{};
    unsigned count=0;

    bool read(const uint8_t (&header)[header_bytes],uint32_t section_offset,uint32_t section_bytes){
        count=0;
        const uint8_t* table=header+table_offset;
        if(std::memcmp(table,"MSNEXT01",8))return true;
        const unsigned size=word(table+8);
        if(!size||size>limit||section_bytes<bank_bytes)return false;
        for(unsigned i=0;i<size;++i){
            const uint32_t file=word(table+12+4*i);
            if((file&(bank_bytes-1))||file<section_offset||file-section_offset>section_bytes-bank_bytes)return false;
            for(unsigned j=0;j<i;++j)if(files[j]==file)return false;
            files[i]=file;
        }
        count=size;
        return true;
    }

private:
    static uint32_t word(const uint8_t* p){
        return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;
    }
};

extern SceneBankPlan ms_scene_bank_plan;
