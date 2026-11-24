// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"

struct OpusDecoder;
struct SpeexResamplerState_;
namespace mslug {
// Eight independent Opus prediction states. Packet and decode workspaces are
// shared because the native mixer advances the voices on one audio task.
class ResidentEffects {
public:
    bool prepare(AssetReader memory,void* scratch);
    ~ResidentEffects();
    bool shared_filter_active() const { return filter_!=nullptr; }
    bool play(unsigned slot,uint32_t offset,unsigned bytes,unsigned channels);
    bool decode(unsigned slot,int16_t* output,unsigned& frames);
private:
    struct Voice {
        OpusDecoder* decoder=nullptr;
        SpeexResamplerState_* resampler=nullptr;
        unsigned cursor=0,end=0,skip=0,valid=0,channels=0,packets=0;
        bool flushed=false;
    } voices_[8]{};
    AssetReader memory_{};
    void* scratch_=nullptr;
    int16_t* filter_=nullptr;
    uint8_t packet_[1275];
    int16_t decoded_[960*2];
};
}

