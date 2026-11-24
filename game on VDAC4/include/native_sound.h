// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace mslug {
// Протокол команд NGH-201, реализованный непосредственно на C++.
// M1 используется только как таблица ресурсов; инструкции Z80 не исполняются.
class NativeSound {
public:
    using Event=void(*)(unsigned,uint32_t,uint32_t);
    void start(const uint8_t* rom,unsigned bytes,Event event);
    void reset(bool bios);
    void command(uint8_t value,uint32_t sample_clock);
    void advance(uint32_t sample_clock);
    unsigned attenuation()const{return attenuation_;}
    uint8_t reply()const{return reply_;}
private:
    // Command bytes 0x20..0xff address 224 entries in each M1 table.
    // Group zero is music, groups 1..16 are effects.
    uint32_t descriptors_[17][224]{};
    uint8_t fade_steps_[224]{};
    Event event_=nullptr;
    uint32_t clock_=0,fade_at_=0,fade_period_=0;
    uint8_t prefix_=0,reply_=0,attenuation_=0,fade_pending_=0;
    bool bios_=true,stop_group_=false,fade_up_=true;
    void emit(unsigned kind,uint32_t descriptor);
    void fade(unsigned speed,bool up);
};
}
