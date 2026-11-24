// SPDX-License-Identifier: MIT
#include "resident_effects.h"
#include <opus.h>
#include <speex/speex_resampler.h>
#include <cstdlib>
#include <cstring>
extern "C" int16_t* ms_effect_filter_create(const SpeexResamplerState*);
extern "C" void ms_effect_filter_attach(SpeexResamplerState*, int16_t*);
extern "C" void ms_effect_filter_destroy_voice(SpeexResamplerState*, const int16_t*);
extern "C" char* scratch_ptr;
extern "C" char* global_stack;
namespace mslug {
namespace {
unsigned word(const uint8_t* p){return p[0]|(unsigned(p[1])<<8)|(unsigned(p[2])<<16)|(unsigned(p[3])<<24);}
}
bool ResidentEffects::prepare(AssetReader memory,void* scratch){
    if(!memory.read_at||!scratch)return false;
    memory_=memory;scratch_=scratch;
    for(auto& voice:voices_){
        voice.decoder=static_cast<OpusDecoder*>(std::malloc(opus_decoder_get_size(2)));
        voice.resampler=speex_resampler_init(2,48000,44100,3,nullptr);
        if(!voice.decoder||!voice.resampler)return false;
        if(&voice==voices_)filter_=ms_effect_filter_create(voice.resampler);
        ms_effect_filter_attach(voice.resampler,filter_);
    }
    return true;
}
ResidentEffects::~ResidentEffects(){
    for(auto& voice:voices_){
        std::free(voice.decoder);
        ms_effect_filter_destroy_voice(voice.resampler,filter_);
    }
    std::free(filter_);
}
bool ResidentEffects::play(unsigned slot,uint32_t offset,unsigned bytes,unsigned channels){
    if(slot>=8||channels<1||channels>2||bytes<18||offset>UINT32_MAX-bytes)return false;
    uint8_t header[16];
    if(!memory_.read_at(memory_.context,offset,header,sizeof header)||std::memcmp(header,"OP20",4))return false;
    auto& v=voices_[slot];
    v.skip=word(header+4);v.valid=word(header+8);v.packets=word(header+12);
    if(!v.packets||!v.valid||uint64_t(v.skip)+v.valid>uint64_t(v.packets)*960)return false;
    v.cursor=offset+16;v.end=offset+bytes;v.channels=channels;v.flushed=false;
    global_stack=scratch_ptr=static_cast<char*>(scratch_);
    if(opus_decoder_init(v.decoder,48000,channels)!=OPUS_OK)return false;
    speex_resampler_reset_mem(v.resampler);
    // SpeexDSP 1.2.1 clears a contiguous prefix on reset. Its second
    // channel starts at mem_alloc_size, beyond that prefix. Flush that
    // history explicitly before a stereo effect takes over this voice.
    if(channels==2){
        unsigned zeros=2*speex_resampler_get_input_latency(v.resampler)+2;
        if(zeros>960)return false;
        std::memset(decoded_,0,zeros*sizeof(*decoded_));
        unsigned discarded=960;
        if(speex_resampler_process_int(v.resampler,1,decoded_,&zeros,decoded_+960,&discarded))return false;
        speex_resampler_reset_mem(v.resampler);
    }
    speex_resampler_skip_zeros(v.resampler);
    return true;
}
bool ResidentEffects::decode(unsigned slot,int16_t* output,unsigned& frames){
    if(slot>=8)return false;
    auto& v=voices_[slot];
    global_stack=scratch_ptr=static_cast<char*>(scratch_);
    frames=0;
    while(!frames){
        unsigned input,first=0;
        if(v.valid){
            uint8_t length[2];
            if(!v.packets||v.end-v.cursor<2||!memory_.read_at(memory_.context,v.cursor,length,2))return false;
            unsigned bytes=length[0]|(unsigned(length[1])<<8);
            v.cursor+=2;
            if(!bytes||bytes>sizeof packet_||bytes>v.end-v.cursor||!memory_.read_at(memory_.context,v.cursor,packet_,bytes))return false;
            v.cursor+=bytes;--v.packets;
            const int n=opus_decode(v.decoder,packet_,bytes,decoded_,960,0);
            if(n!=960)return false;
            first=v.skip<960?v.skip:960;v.skip-=first;
            input=960-first;if(input>v.valid)input=v.valid;v.valid-=input;
            if(!input)continue;
        }else{
            if(v.flushed)return false;
            input=speex_resampler_get_input_latency(v.resampler)+2;
            if(input>960)return false;
            std::memset(decoded_,0,input*v.channels*sizeof(int16_t));
            v.flushed=true;
        }
        unsigned consumed=input;frames=2048/v.channels;
        const int error=v.channels==2?speex_resampler_process_interleaved_int(v.resampler,decoded_+2*first,&consumed,output,&frames):
            speex_resampler_process_int(v.resampler,0,decoded_+first,&consumed,output,&frames);
        if(error||consumed!=input)return false;
    }
    return true;
}
}

