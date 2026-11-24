// SPDX-License-Identifier: MIT
#include "ogg_opus.h"
#include <opusfile.h>
#include <speex/speex_resampler.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" char* scratch_ptr;
extern "C" char* global_stack;

namespace mslug {
bool OggOpus::reserve_pcm(){
    if(!pcm_)pcm_=static_cast<int16_t*>(std::malloc(2*sample_capacity*sizeof(*pcm_)));
    return pcm_!=nullptr;
}
void OggOpus::close(){
    close_stream();
    std::free(pcm_);pcm_=nullptr;
}
void OggOpus::close_stream(){
    if(file_){op_free(file_);file_=nullptr;}
    if(resampler_){speex_resampler_destroy(resampler_);resampler_=nullptr;}
}

int OggOpus::read(void* context,unsigned char* data,int request){
    auto& stream=*static_cast<OggOpus*>(context);
    unsigned size=stream.bytes_-stream.cursor_;
    if(size>unsigned(request))size=unsigned(request);
    if(size&&!stream.reader_.read_at(stream.reader_.context,stream.base_+stream.cursor_,data,size))return -1;
    stream.cursor_+=size;
    return int(size);
}

int OggOpus::seek(void* context,int64_t displacement,int origin){
    auto& stream=*static_cast<OggOpus*>(context);
    int64_t from;
    switch(origin){
    case SEEK_SET:from=0;break;
    case SEEK_CUR:from=stream.cursor_;break;
    case SEEK_END:from=stream.bytes_;break;
    default:return -1;
    }
    if(displacement< -from||displacement>stream.bytes_-from)return -1;
    stream.cursor_=uint32_t(from+displacement);
    return 0;
}

int64_t OggOpus::tell(void* context){return static_cast<OggOpus*>(context)->cursor_;}

bool OggOpus::start(AssetReader reader,uint32_t base,uint32_t bytes,uint32_t frames,unsigned channels,uint32_t skip){
    close_stream();
    if(!scratch_||skip>=frames||!channels||channels>2)return fail("OPUS WORKSPACE OR RANGE");
    if(!reserve_pcm())return fail("OPUS PCM MEMORY");
    reader_=reader;base_=base;bytes_=bytes;cursor_=0;
    channels_=channels;remaining_=frames-skip;flushed_=false;
    global_stack=scratch_ptr=scratch_;
    // Sequential clips can start from their prefetched prefix. Seeking is
    // needed only when the audio task joins a track already in progress.
    const OpusFileCallbacks callbacks{read,skip?seek:nullptr,skip?tell:nullptr,nullptr};
    file_=op_open_callbacks(this,&callbacks,nullptr,0,nullptr);
    if(!file_||op_channel_count(file_,0)!=int(channels_))return fail("OPUS OPEN");
    if(skip&&op_pcm_seek(file_,uint64_t(skip)*160/147))return fail("OPUS SEEK");
    resampler_=speex_resampler_init(channels_,48000,44100,3,nullptr);
    if(!resampler_)return fail("OPUS RESAMPLER OPEN");
    speex_resampler_skip_zeros(resampler_);
    return true;
}

bool OggOpus::decode(int32_t* output,unsigned capacity,unsigned& frames){
    global_stack=scratch_ptr=scratch_;
    int16_t* resampled=pcm_+sample_capacity;
    const unsigned space=capacity<sample_capacity?capacity:sample_capacity;
    do{
        const int count=op_read(file_,pcm_,int(space),nullptr);
        if(count<0||op_channel_count(file_,-1)!=int(channels_))return fail("OPUS DECODE");
        unsigned input=unsigned(count);
        if(!input){
            if(flushed_)return fail("OPUS PREMATURE END");
            input=unsigned(speex_resampler_get_input_latency(resampler_))+2;
            std::memset(pcm_,0,input*channels_*sizeof *pcm_);
            flushed_=true;
        }
        frames=space/channels_;
        unsigned consumed=input;
        if(speex_resampler_process_interleaved_int(resampler_,pcm_,&consumed,resampled,&frames)||consumed!=input)
            return fail("OPUS RESAMPLE");
    }while(!frames);
    if(frames>remaining_)frames=remaining_;
    remaining_-=frames;
    for(unsigned i=0;i<frames*channels_;++i)output[i]=int32_t(resampled[i])*65536;
    return true;
}
}
