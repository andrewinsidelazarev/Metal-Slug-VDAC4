// SPDX-License-Identifier: MIT
#include "audio_bank.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
#define API extern "C" __declspec(dllexport)
namespace {
mslug::AudioBank bank;
FILE* file;
std::vector<uint8_t> decoder;
bool read(void*,uint32_t at,uint8_t* out,unsigned bytes){return !std::fseek(file,long(at),SEEK_SET)&&std::fread(out,1,bytes,file)==bytes;}
}
API int ms_bank_open(const char* path){
    file=std::fopen(path,"rb");if(!file)return 0;std::fseek(file,0,SEEK_END);unsigned bytes=unsigned(std::ftell(file));
    decoder.resize(mslug::AudioBank::decoder_bytes());return bank.start({nullptr,read},0,bytes,decoder.data());
}
API int ms_bank_play(unsigned descriptor,unsigned skip){bank.stop_music();bank.stop_effects();return bank.play(descriptor,skip);}
API int ms_bank_render(float* out,unsigned frames){return bank.render(out,frames);}
API int ms_bank_command(unsigned descriptor){return bank.play(descriptor);}
API const char* ms_bank_error(){return bank.error();}
API void ms_bank_stop_group(unsigned group){bank.stop_group(group);}
