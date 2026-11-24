// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {MS_AUDIO_MUSIC=1,MS_AUDIO_EFFECT=2,MS_AUDIO_STOP_MUSIC=3,MS_AUDIO_STOP_EFFECTS=4,MS_AUDIO_STOP_GROUP=5};
void ms_audio_event(unsigned kind,uint32_t descriptor,uint32_t sample_clock);
void ms_audio_driver_state(uint32_t sample_clock,unsigned attenuation);
int64_t ms_sound_clock(void);
#ifdef __cplusplus
}
#endif
