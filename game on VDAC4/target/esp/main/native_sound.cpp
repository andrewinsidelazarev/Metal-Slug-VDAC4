// SPDX-License-Identifier: MIT
// Нативный звуковой протокол. На цели нет процессора/таймерного цикла Z80.
#include "port.h"
#include "native_sound.h"
#include "audio_events.h"
extern "C" {
#include "ng_internal.h"
#include <neogeorecomp/cpu.h>
}
namespace {mslug::NativeSound driver;bool bios=true;
uint32_t clock_now(){return uint32_t(ng_cycles/216);}}
extern "C" {
int audio_init(const uint8_t* m1,size_t bytes,const uint8_t*,const uint8_t* const*,const size_t*,int){driver.start(m1,unsigned(bytes),ms_audio_event);bios=true;return 0;}
void audio_reset(){driver.reset(bios);}
void audio_select_bios_rom(int value){bool next=value!=0;if(next!=bios){bios=next;driver.reset(bios);}}
void audio_shutdown(){}
void audio_sync(){driver.advance(clock_now());ms_audio_driver_state(clock_now(),driver.attenuation());}
void audio_command(uint8_t value){driver.command(value,clock_now());ms_audio_driver_state(clock_now(),driver.attenuation());}
uint8_t audio_reply(){audio_sync();return driver.reply();}
size_t audio_take_samples(int16_t*,size_t){return 0;}
int64_t ms_sound_clock(){return ng_cycles/3;}
unsigned ms_sound_reply_warnings;
unsigned ms_sound_service_try(){return 0;}
}
