// SPDX-License-Identifier: MIT
#include <stdio.h>
#define audio_command trace_command
#define audio_reply trace_reply
#include "audio.c"
#undef audio_command
#undef audio_reply
void audio_command(uint8_t command) {
    fprintf(stderr,"[sound-command] %lld %u %u\n",(long long)ng_cycles,command,s_use_bios_rom);
    trace_command(command);
}
uint8_t audio_reply(void) {
    static unsigned previous=256;
    uint8_t reply=trace_reply();
    if(reply!=previous){previous=reply;fprintf(stderr,"[sound-reply] %lld %u %u\n",(long long)ng_cycles,reply,s_use_bios_rom);}
    return reply;
}
