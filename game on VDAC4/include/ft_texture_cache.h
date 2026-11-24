// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace mslug {
// HQ mode shares all RAM_G banks and pins individual resources referenced by
// either displayed generation or the list currently being built.
class FtTextureCache {
public:
    static constexpr unsigned banks=3,slots=768,key_bytes=24,page_bytes=512,pages=2048;
    // band: до трёх полос рисования и наибольший непрозрачный прямоугольник
    // (по 4 байта: верх, низ, лево, право в точках текстуры); пустой — низ<=верх.
    // Заполняет только родной рендер.
    struct Texture {uint32_t palette=0,source=0;uint16_t palette_bytes=0,pixel_bytes=0,bright=0,format=16;uint32_t geometry=0;uint8_t band[16]{};};
    static_assert(sizeof(Texture)==36,"Texture metadata grew");
    void reset();
    void shared(bool enabled){shared_=enabled;reset();}
    void submitted();
    void clear_bank(unsigned bank);
    void begin(unsigned bank,unsigned reserved_bytes=0);
    bool find(const void* key,unsigned bytes,Texture& result);
    bool find_elsewhere(const void* key,unsigned bytes,Texture& result) const;
    bool store(const void* key,unsigned bytes,unsigned palette_bytes,unsigned pixel_bytes,unsigned bright,Texture& result,uint32_t geometry=0,unsigned format=16,const uint8_t* band=nullptr);
private:
    static constexpr uint16_t none=65535,temporary=65534;
    struct Entry {
        uint32_t hash=0,epoch=0,visible=0;
        uint16_t key_size=0,next=none,page=0,count=0;
        uint16_t older=none,newer=none;
        Texture texture;
        uint8_t key[key_bytes]{};
    } entries_[banks][slots];
    uint16_t heads_[banks][512]{},owners_[banks][pages]{};
    uint32_t epoch_=0;
    unsigned bank_=0,hand_[banks]{};
    bool shared_=false;
    uint32_t submitted_=0;
    uint16_t touched_[banks*slots]{};
    unsigned touched_count_=0;
    uint32_t free_slots_[banks*slots/32]{};
    uint16_t oldest_=none,newest_=none;
    Entry& entry(unsigned i){return entries_[i/slots][i%slots];}
    const Entry& entry(unsigned i)const{return entries_[i/slots][i%slots];}
    uint16_t& owner(unsigned i){return owners_[i/pages][i%pages];}
    bool protected_entry(const Entry& e)const{return e.epoch==epoch_||(e.visible&&submitted_-e.visible<2);}
    bool shared_find(const void* key,unsigned bytes,Texture& result);
    bool shared_store(const void* key,unsigned bytes,unsigned palette_bytes,unsigned pixel_bytes,unsigned bright,Texture& result,uint32_t geometry,unsigned format,const uint8_t* band);
    void shared_erase(unsigned i);
    void shared_touch(unsigned i);
    void shared_unlink(unsigned i);
    static uint32_t hash(const void* key,unsigned bytes);
    void erase(unsigned entry);
};
}
