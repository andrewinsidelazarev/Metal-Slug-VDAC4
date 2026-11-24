// SPDX-License-Identifier: MIT
#pragma once
#include "async_assets.h"

struct OggOpusFile;
struct SpeexResamplerState_;

namespace mslug {
class OggOpus {
public:
    static constexpr unsigned scratch_bytes=120000;
    ~OggOpus(){close();}
    void workspace(void* scratch){scratch_=static_cast<char*>(scratch);}
    bool start(AssetReader reader,uint32_t base,uint32_t bytes,uint32_t frames,unsigned channels,uint32_t skip);
    bool decode(int32_t* output,unsigned capacity,unsigned& frames);
    bool reserve_pcm();
    void close();
    uint32_t buffered_bytes()const{return cursor_;}
    const char* error()const{return error_;}
private:
    static constexpr unsigned sample_capacity=2048;
    static int read(void*,unsigned char*,int);
    static int seek(void*,int64_t,int);
    static int64_t tell(void*);
    bool fail(const char* error){error_=error;return false;}

    AssetReader reader_{};
    OggOpusFile* file_=nullptr;
    SpeexResamplerState_* resampler_=nullptr;
    char* scratch_=nullptr;
    const char* error_="OPUS NOT OPEN";
    uint32_t base_=0,bytes_=0,cursor_=0,remaining_=0;
    unsigned channels_=0;
    bool flushed_=false;
    void close_stream();
    int16_t* pcm_=nullptr;
};
}
