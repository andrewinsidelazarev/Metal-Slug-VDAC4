// SPDX-License-Identifier: MIT
#include "audio_bank.h"
#include <cstring>
#include <cstdlib>
#if defined(__GNUC__)
#define MS_HOT_INLINE __attribute__((always_inline)) inline
#else
#define MS_HOT_INLINE inline
#endif
namespace mslug {
namespace {
uint32_t u32(const uint8_t* p){return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;}
uint32_t crc(const uint8_t* data,unsigned n){uint32_t c=~0u;for(unsigned i=0;i<n;++i){c^=data[i];for(unsigned b=0;b<8;++b)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return ~c;}
unsigned smaller(unsigned a,unsigned b){return a<b?a:b;}
constexpr unsigned codec_mask=11,flac_music=1,pcm_effect=2,ima_music=3,opus_music=8,ima_effect=9,opus_effect=10,loop=4;
bool effect_codec(unsigned codec){return codec==pcm_effect||codec==ima_effect||codec==opus_effect;}
constexpr unsigned ima_block_bytes=1024;
// 8 КиБ: на плате каждое чтение E4 стоит ~24 мс постоянных затрат плюс ~1,3 мс на КиБ, а эффект читается
// подряд. Страницы выровнены по 8 КиБ внутри раздела AUDIO (он выровнен по 32 КиБ) и не пересекают слот Evo 16 КиБ.
constexpr unsigned effect_page_bytes=8192;
constexpr unsigned ima_frames(unsigned channels){return 1+(ima_block_bytes/channels-4)*2;}
constexpr int ima_steps[]={
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
    157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,
    1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,
    9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
};
constexpr int ima_index_delta[]={-1,-1,-1,-1,2,4,6,8};
// Each IMA magnitude has the same next index for either sign. Keep the
// separately rounded shift terms used by the original decoder.
struct ImaSteps {
    uint32_t next[89][8]{};
    constexpr ImaSteps(){
        for(int index=0;index<89;++index)for(unsigned code=0;code<8;++code){
            const int step=ima_steps[index];
            const unsigned magnitude=(step>>3)+(code&4?step:0)+(code&2?step>>1:0)+(code&1?step>>2:0);
            const int updated=index+ima_index_delta[code];
            next[index][code]=(magnitude<<8)|unsigned(updated<0?0:updated>88?88:updated);
        }
    }
};
constexpr ImaSteps ima_transitions{};
// The same transitions for all 16 codes with the sign folded in: (signed delta << 8) | next index. The decoder
// of ima_read takes one load per sample and no branch on the sign bit (k21: 8 M instructions/s at the boss).
struct ImaSigned {
    int32_t next[89*16]{};
    constexpr ImaSigned(){
        for(unsigned index=0;index<89;++index)for(unsigned code=0;code<16;++code){
            const uint32_t t=ima_transitions.next[index][code&7];
            const int32_t delta=int32_t(t>>8);
            next[index*16+code]=int32_t((uint32_t(code&8?-delta:delta)<<8)|(t&255));
        }
    }
};
constexpr ImaSigned ima_signed{};
struct ImaChannel {
    int sample,index;
    // Встраивается: при -Os иначе это вызов на каждый отсчёт.
    MS_HOT_INLINE int decode(unsigned code){
        const uint32_t transition=ima_transitions.next[index][code&7];
        const int delta=int(transition>>8);
        index=int(transition&255);
        sample+=code&8?-delta:delta;
        if(sample<-32768)sample=-32768;
        if(sample>32767)sample=32767;
        return sample;
    }
};
template<class Sample> bool unpack_ima(const uint8_t* data,unsigned channels,Sample* samples){
    constexpr int multiplier=sizeof(Sample)==sizeof(int16_t)?1:65536;
    ImaChannel state[2];
    for(unsigned c=0;c<channels;++c){
        const auto* h=data+4*c;
        const int sample=h[0]|(int(h[1])<<8);
        if(h[2]>88||h[3])return false;
        state[c]={sample>=32768?sample-65536:sample,h[2]};
        samples[c]=Sample(state[c].sample*multiplier);
    }
    // Mono effect blocks store consecutive sample pairs. Keep the predictor
    // local and avoid a channel/stripe traversal for these common blocks.
    if(channels==1){
        auto decoder=state[0];
        Sample* out=samples+1;
        for(unsigned offset=4;offset<ima_block_bytes;++offset){
            const unsigned code=data[offset];
            *out++=Sample(decoder.decode(code&15)*multiplier);
            *out++=Sample(decoder.decode(code>>4)*multiplier);
        }
        return true;
    }
    unsigned frame=1;
    for(unsigned offset=4*channels;offset<ima_block_bytes;offset+=4*channels){
        for(unsigned c=0;c<channels;++c)for(unsigned i=0;i<4;++i){
            const unsigned code=data[offset+4*c+i];
            const unsigned sample=(frame+2*i)*channels+c;
            samples[sample]=Sample(state[c].decode(code&15)*multiplier);
            samples[sample+channels]=Sample(state[c].decode(code>>4)*multiplier);
        }
        frame+=8;
    }
    return true;
}
// Группа g блока IMA — кадры 1+8g..8+8g: у канала ch четыре байта по смещению 4*channels*(g+1)+4*ch,
// младший полубайт — кадр 2i группы, старший — 2i+1 (тот же порядок, что у unpack_ima).
// Same arithmetic as ImaChannel::decode: index and code select (delta, next index), clamp to 16 bits.
// Built with -O2 and per channel count (1 or 2), so table base, bounds and strides stay in registers.
#pragma GCC push_options
#pragma GCC optimize("O2")
template<unsigned Channels> void ima_group(int32_t* sample,int32_t* index,const uint8_t* data,unsigned group,int16_t* out){
    const int32_t* table=ima_signed.next;
    for(unsigned ch=0;ch<Channels;++ch){
        int s=sample[ch];unsigned at=unsigned(index[ch])*16;
        const uint8_t* p=data+4*Channels*(group+1)+4*ch;
        int16_t* o=out+ch;
        for(unsigned i=0;i<4;++i){
            const unsigned code=p[i];
            int32_t e=table[at+(code&15)];
            s+=e>>8;s=s<-32768?-32768:s>32767?32767:s;at=unsigned(e&255)*16;
            o[0]=int16_t(s);
            e=table[at+(code>>4)];
            s+=e>>8;s=s<-32768?-32768:s>32767?32767:s;at=unsigned(e&255)*16;
            o[Channels]=int16_t(s);
            o+=2*Channels;
        }
        sample[ch]=s;index[ch]=int32_t(at/16);
    }
}
void ima_group(int32_t* sample,int32_t* index,const uint8_t* data,unsigned channels,unsigned group,int16_t* out){
    if(channels==1)ima_group<1>(sample,index,data,group,out);
    else ima_group<2>(sample,index,data,group,out);
}
#pragma GCC pop_options
}
bool AudioBank::ima_begin(ImaCursor& c,const uint8_t* data,unsigned channels){
    for(unsigned ch=0;ch<channels;++ch){
        const auto* h=data+4*ch;
        const int sample=h[0]|(int(h[1])<<8);
        if(h[2]>88||h[3])return false;
        c.sample[ch]=sample>=32768?sample-65536:sample;c.index[ch]=h[2];
    }
    c.frame=0;c.pending_at=c.pending_count=0;
    return true;
}
unsigned AudioBank::ima_read(ImaCursor& c,const uint8_t* data,unsigned channels,int16_t* out,unsigned count){
    const unsigned frames=ima_frames(channels);
    unsigned done=0;
    if(!c.frame&&count){
        for(unsigned ch=0;ch<channels;++ch)out[ch]=int16_t(c.sample[ch]);
        out+=channels;done=1;c.frame=1;
    }
    for(;done<count&&c.pending_at<c.pending_count;++done,++c.pending_at,++c.frame,out+=channels)
        for(unsigned ch=0;ch<channels;++ch)out[ch]=c.pending[c.pending_at*channels+ch];
    // Кадров в блоке 1+8k: после заголовка и добранной группы c.frame-1 кратно 8.
    for(;count-done>=8&&c.frame<frames;done+=8,c.frame+=8,out+=8*channels)
        ima_group(c.sample,c.index,data,channels,(c.frame-1)/8,out);
    if(done<count&&c.frame<frames){
        ima_group(c.sample,c.index,data,channels,(c.frame-1)/8,c.pending);
        c.pending_count=8;c.pending_at=0;
        for(;done<count;++done,++c.pending_at,++c.frame,out+=channels)
            for(unsigned ch=0;ch<channels;++ch)out[ch]=c.pending[c.pending_at*channels+ch];
    }
    return done;
}
bool AudioBank::ima_skip(ImaCursor& c,const uint8_t* data,unsigned channels,unsigned frames){
    while(frames){
        const unsigned n=ima_read(c,data,channels,ima_scratch_,smaller(frames,block));
        if(!n)return fail("IMA SEEK");
        frames-=n;
    }
    return true;
}
bool AudioBank::read(uint32_t at,void* data,unsigned n){
    if(at>bytes_||n>bytes_-at)return fail("AUDIO BANK READ");
    const uint32_t began=cycles_?cycles_():0;
    bool ok=reader_.read_at(reader_.context,base_+at,static_cast<uint8_t*>(data),n);
    if(cycles_)input_cycles_+=cycles_()-began;
    if(!ok)return fail("AUDIO BANK READ");
    return true;
}
void AudioBank::clear_warm(){
    for(auto& part:warm_){
        for(auto* page:part.pages)std::free(page);
        part={};
    }
    warm_count_=warm_frames_=0;
}
AudioBank::~AudioBank(){clear_warm();std::free(header_);std::free(owned_flac_);std::free(effect_blocks_);}
bool AudioBank::start(AssetReader reader,uint32_t offset,uint32_t bytes,void* memory){
    clear_warm();std::free(header_);header_=nullptr;
    std::free(owned_flac_);owned_flac_=nullptr;decoder_=nullptr;
    reader_=reader;base_=offset;bytes_=bytes;error_="";clock_=input_cycles_=0;music_=Voice{};
    reset_effect_cache();
    resident_begin_=resident_end_=0;effect_decoders_=nullptr;
    attack_count_=attack_hits_=0;opus_.close();ima_music_=ima_effects_=opus_music_=opus_started_=false;decode_prof_=effect_prof_={};stop_effects();
    std::free(effect_blocks_);effect_blocks_=nullptr;
    for(auto& encoded:ima_blocks_)encoded.offset=UINT32_MAX;
    uint8_t prefix[32]{};
    if(!reader.read_at||bytes<2048||offset>UINT32_MAX-bytes||!read(0,prefix,32))return fail("AUDIO HEADER READ");
    unsigned length=u32(prefix+12);count_=u32(prefix+20);
    if(std::memcmp(prefix,"MSAUD001",8)||u32(prefix+8)!=1||u32(prefix+16)!=rate||!count_||count_>512||
       length<64+count_*48||length>32768||(length&2047)||length>bytes||u32(prefix+28)!=bytes)return fail("AUDIO HEADER FORMAT");
    header_=static_cast<uint8_t*>(std::malloc(length));
    if(!header_||!read(0,header_,length))return fail("AUDIO CATALOG MEMORY/READ");
    unsigned expected=u32(header_+24);std::memset(header_+24,0,4);if(crc(header_,length)!=expected)return fail("AUDIO HEADER CRC");
    bool flac=false;
    uint32_t previous=0;
    for(unsigned i=0;i<count_;++i){
        Clip clip;std::memcpy(&clip,header_+64+i*48,48);
        const unsigned codec=clip.flags&codec_mask;
        if(codec==flac_music&&(clip.parts[0].frames||clip.parts[1].frames))flac=true;
        if(!clip.descriptor||clip.descriptor<=previous||(codec!=flac_music&&!effect_codec(codec)&&codec!=ima_music&&codec!=opus_music)||
           (clip.flags&~(codec_mask|loop))||
           !clip.channels||clip.channels>2||clip.reserved[0]||clip.reserved[1])return fail("AUDIO CATALOG FORMAT");
        for(const auto& p:clip.parts)if(p.frames?(p.offset<length||p.offset>bytes||p.bytes>bytes-p.offset||!p.bytes):bool(p.offset||p.bytes))return fail("AUDIO PART BOUNDS");
        // Пустой клип — звук только ADPCM-A (его играет живой движок); вступление без тела — ошибка.
        if(!clip.parts[1].frames&&clip.parts[0].frames)return fail("AUDIO BODY EMPTY");
        if(codec==pcm_effect)for(const auto& p:clip.parts)if(uint64_t(p.frames)*clip.channels*2!=p.bytes)return fail("PCM EFFECT SIZE");
        if(codec==ima_music||codec==ima_effect){
            const unsigned block_frames=ima_frames(clip.channels);
            for(const auto& p:clip.parts){
                const uint64_t blocks=(uint64_t(p.frames)+block_frames-1)/block_frames;
                if(blocks*ima_block_bytes!=p.bytes||(p.offset&(ima_block_bytes-1)))return fail("IMA PART FORMAT");
            }
            if(codec==ima_music)ima_music_=true;
            else ima_effects_=true;
        }
        if(codec==opus_music){
            for(const auto& p:clip.parts)if(p.frames&&(p.bytes<128||(p.offset&2047)))return fail("OPUS PART FORMAT");
            opus_music_=true;
        }
        if(codec==opus_effect)for(const auto& part:clip.parts)if(part.bytes){
            if(part.bytes<18)return fail("OPUS EFFECT SIZE");
            if(!resident_end_||part.offset<resident_begin_)resident_begin_=part.offset;
            if(part.offset+part.bytes>resident_end_)resident_end_=part.offset+part.bytes;
        }
        previous=clip.descriptor;
    }
    if(opus_music_&&!opus_.reserve_pcm())return fail("OPUS PCM MEMORY");
    if(resident_end_>resident_begin_){
        effect_blocks_=static_cast<EffectBlock*>(std::malloc(8*sizeof(EffectBlock)));
        if(!effect_blocks_)return fail("OPUS EFFECT MEMORY");
        for(unsigned i=0;i<8;++i)effect_blocks_[i].offset=UINT32_MAX;
    }
    if(!flac)return true;
    if(!memory)memory=owned_flac_=std::malloc(decoder_bytes());
    decoder_=memory?fx_flac_init(memory,1024,2):nullptr;return decoder_?true:fail("FLAC DECODER MEMORY");
}
unsigned AudioBank::warm_effect(uint32_t descriptor){
    if(!effect_decoders_||!effect_blocks_||warm_count_==4)return 0;
    Clip clip{};
    for(unsigned i=0;i<count_;++i){
        if(u32(header_+64+i*48)==descriptor){std::memcpy(&clip,header_+64+i*48,48);break;}
    }
    const auto& part=clip.parts[1];
    if((clip.flags&codec_mask)!=opus_effect||clip.parts[0].frames||!part.frames||
       part.frames>8*8192u/clip.channels)return 0;
    auto& warm=warm_[warm_count_];
    const unsigned samples=part.frames*clip.channels;
    const unsigned pages=(samples+8191)/8192;
    for(unsigned i=0;i<pages;++i){
        warm.pages[i]=static_cast<int16_t*>(std::malloc(2*smaller(8192,samples-i*8192)));
        if(!warm.pages[i]){
            for(auto* page:warm.pages)std::free(page);
            warm={};return 0;
        }
    }
    bool ok=effect_decoders_->play(0,part.offset-resident_begin_,part.bytes,clip.channels);
    unsigned copied=0;
    auto* buffer=effect_blocks_[0].samples;
    while(ok&&copied<samples){
        unsigned frames=0;
        ok=effect_decoders_->decode(0,buffer,frames)&&frames;
        const unsigned n=ok?smaller(samples-copied,frames*clip.channels):0;
        for(unsigned k=0;k<n;){
            const unsigned at=(copied+k)%8192,count=smaller(n-k,8192-at);
            std::memcpy(warm.pages[(copied+k)/8192]+at,buffer+k,count*2);
            k+=count;
        }
        copied+=n;
    }
    if(!ok){for(auto* page:warm.pages)std::free(page);warm={};return 0;}
    warm.offset=part.offset;warm.frames=part.frames;warm.channels=clip.channels;
    ++warm_count_;return samples*2;
}
bool AudioBank::find_clip(uint32_t descriptor,Clip& result)const{
    unsigned lo=0,hi=count_;
    while(lo<hi){unsigned mid=(lo+hi)/2;uint32_t key=u32(header_+64+mid*48);if(key<descriptor)lo=mid+1;else hi=mid;}
    if(lo==count_||u32(header_+64+lo*48)!=descriptor)return false;
    std::memcpy(&result,header_+64+lo*48,48);return true;
}
bool AudioBank::lookup(uint32_t descriptor,Clip& result){
    return find_clip(descriptor,result)||fail("AUDIO DESCRIPTOR MISSING");
}
bool AudioBank::prefetch_range(uint32_t descriptor,uint32_t& file,unsigned& bytes)const{
    Clip clip;
    if(!find_clip(descriptor,clip))return false;
    const auto& p=clip.parts[clip.parts[0].frames?0:1];
    if((clip.flags&codec_mask)==opus_effect)return false;
    if(!p.bytes)return false;
    file=base_+p.offset;bytes=smaller(p.bytes,8192);return true;
}
bool AudioBank::music_input_range(uint32_t& file,unsigned& bytes)const{
    if(!music_.active)return false;
    const auto& part=music_.clip.parts[music_.part];
    uint32_t at=opus_started_?opus_.buffered_bytes():file_at_;
    if(at>=part.bytes)return false;
    file=base_+part.offset+at;
    bytes=part.bytes-at;
    return true;
}
void AudioBank::reset_effect_cache(){
    cache_slots_=0;cache_clock_=0;pinned_first_=pinned_count_=0;
    for(auto& entry:entries_)entry=CacheEntry{};
    for(auto& tag:filled_pages_)tag.store(0,std::memory_order_relaxed);
    auto add=[&](unsigned arena,unsigned at){
        auto& entry=entries_[cache_slots_++];entry.arena=uint8_t(arena);entry.at=at;
    };
    // Every encoded effect page is effect_page_bytes except the end of the bank.
    // Lay out the slots once, and retain partial arenas for a short final page.
    for(unsigned i=0;i<cache_arenas;++i)
        for(unsigned p=0;p<arena_bytes_[i]/effect_page_bytes&&cache_slots_<cache_entries;++p)
            add(i,p*effect_page_bytes);
    for(unsigned i=0;i<cache_arenas&&cache_slots_<cache_entries;++i)
        if(arena_bytes_[i]%effect_page_bytes)add(i,arena_bytes_[i]/effect_page_bytes*effect_page_bytes);
}
// Страница эффекта с искажёнными байтами: её копия в аренах (и закреплённая) читается заново.
void AudioBank::drop_effect_page(uint32_t page){
    for(unsigned i=0;i<cache_slots_;++i){auto& e=entries_[i];if(e.valid&&e.offset==page)e.filled=0;}
    const unsigned key=page/effect_page_bytes;
    auto& tag=filled_pages_[key%cache_entries];
    if(tag.load(std::memory_order_relaxed)==key+1)tag.store(0,std::memory_order_relaxed);
}
void AudioBank::effect_cache(unsigned arena,uint8_t* memory,unsigned bytes){
    if(arena<cache_arenas){arena_[arena]=memory;arena_bytes_[arena]=memory?bytes:0;}
    reset_effect_cache();
}
int AudioBank::pin_effect_body(uint32_t descriptor){
    if(!ima_effects_||pinned_count_)return 0;
    // The profile is optional across DAT versions.
    Clip clip{};
    if(!find_clip(descriptor,clip)||(clip.flags&codec_mask)!=ima_effect)return 0;
    const auto& part=clip.parts[1];
    if(!part.bytes)return 0;
    const unsigned first=part.offset/effect_page_bytes,last=(part.offset+part.bytes-1)/effect_page_bytes;
    const unsigned count=last-first+1;
    if(count>cache_slots_/3)return 0;
    for(unsigned i=0;i<count;++i){
        const auto& e=entries_[i];
        if(arena_bytes_[e.arena]-e.at<effect_page_bytes)return 0;
    }
    for(unsigned i=0;i<count;++i){
        auto& e=entries_[i];
        const unsigned offset=(first+i)*effect_page_bytes;
        const unsigned bytes=smaller(effect_page_bytes,bytes_-offset);
        if(!read(offset,arena_[e.arena]+e.at,bytes))return -1;
        e.offset=offset;e.bytes=bytes;e.filled=bytes;e.valid=true;
    }
    pinned_first_=first;pinned_count_=count;
    return int(part.bytes);
}
bool AudioBank::effect_range_cached(uint32_t file,unsigned bytes)const{
    if(!bytes||file<base_||file-base_>=bytes_||bytes>bytes_-(file-base_))return false;
    const unsigned relative=file-base_,page=relative/effect_page_bytes;
    if(page-pinned_first_<pinned_count_&&
       (relative+bytes-1)/effect_page_bytes-pinned_first_<pinned_count_)return true;
    if(bytes>effect_page_bytes-relative%effect_page_bytes)return false;
    return filled_pages_[page%cache_entries].load(std::memory_order_relaxed)==page+1;
}
void AudioBank::effect_attacks(const uint16_t* blocks,const uint8_t* const* pages,unsigned count){
    attack_count_=attack_hits_=0;
    if(!blocks||!pages||count>256)return;
    for(unsigned i=0;i<(count+15)/16;++i){
        if(!pages[i])return;
        attack_pages_[i]=pages[i];
    }
    for(unsigned i=0;i<count;++i){
        if(blocks[i]>=bytes_/ima_block_bytes)return;
        unsigned pos=i;
        while(pos&&attacks_[pos-1].block>blocks[i]){attacks_[pos]=attacks_[pos-1];--pos;}
        if(pos&&attacks_[pos-1].block==blocks[i])return;
        attacks_[pos]={blocks[i],uint16_t(i)};
    }
    attack_count_=count;
}
int AudioBank::cache_find(uint32_t offset,uint32_t bytes){
    if(!bytes||bytes>effect_page_bytes)return -1;
    const unsigned pinned=offset/effect_page_bytes-pinned_first_;
    if(pinned<pinned_count_)return int(pinned);
    int chosen=-1;
    for(unsigned i=pinned_count_;i<cache_slots_;++i){
        auto& e=entries_[i];
        if(e.valid&&e.offset==offset&&e.bytes==bytes){e.used=++cache_clock_;return int(i);}
        if(bytes>arena_bytes_[e.arena]-e.at)continue;
        if(chosen<0||(entries_[chosen].valid&&(!e.valid||int32_t(e.used-entries_[chosen].used)<0)))chosen=int(i);
    }
    if(chosen<0)return -1;
    auto& e=entries_[chosen];
    if(e.valid){
        const unsigned page=e.offset/effect_page_bytes;
        auto& tag=filled_pages_[page%cache_entries];
        if(tag.load(std::memory_order_relaxed)==page+1)tag.store(0,std::memory_order_relaxed);
    }
    e.offset=offset;e.bytes=bytes;e.filled=0;e.used=++cache_clock_;e.valid=true;
    return chosen;
}
void AudioBank::hint_effect_page(Voice& voice,uint32_t page){
    if(!effect_hint_||voice.hint_page==page)return;
    voice.hint_page=page;
    const auto& part=voice.clip.parts[voice.part];
    uint32_t end=part.offset+part.bytes;
    uint32_t next=page;
    bool can_wrap=voice.part==0||(voice.clip.flags&loop);
    // Stereo consumes encoded pages twice as fast. Keep the same playback
    // time ahead for both channel counts without fetching the rest of a clip.
    for(unsigned i=0;i<voice.clip.channels;++i){
        if(end-next<=effect_page_bytes){
            const auto& following=voice.clip.parts[1];
            if(!can_wrap||!following.bytes)return;
            can_wrap=false;
            next=following.offset&~(effect_page_bytes-1);
            end=following.offset+following.bytes;
        }else next+=effect_page_bytes;
        if(next==page)continue;
        const unsigned bytes=smaller(effect_page_bytes,bytes_-next);
        if(!effect_range_cached(base_+next,bytes))effect_hint_(base_+next,bytes);
    }
}
bool AudioBank::effect_read(Voice& v,uint32_t offset,void* out,unsigned n){
    auto* output=static_cast<uint8_t*>(out);
    unsigned done=0;
    while(done<n){uint32_t page=offset&~(effect_page_bytes-1),inside=offset-page;
        unsigned bytes=smaller(effect_page_bytes,bytes_-page),take=smaller(n-done,bytes-inside);
        int e=v.cache_page;
        // Consecutive blocks of a voice normally stay in the same page. The
        // slot is only a hint: other voices may have evicted/reused it, and
        // effect_cache() may have reset all entries since the preceding call.
        if(e>=0&&entries_[e].valid&&entries_[e].offset==page&&entries_[e].bytes==bytes){
            entries_[e].used=++cache_clock_;++cache_fast_hits_;
        }else e=cache_find(page,bytes);
        v.cache_page=e;
        if(e<0){if(!read(offset,output+done,take))return false;++cache_reads_;}
        else{auto& ce=entries_[e];
            if(ce.filled==ce.bytes)++cache_hits_;
            else{
                if(!read(page,arena_[ce.arena]+ce.at,ce.bytes))return false;
                ce.filled=ce.bytes;++cache_reads_;
                const unsigned key=page/effect_page_bytes;
                filled_pages_[key%cache_entries].store(key+1,std::memory_order_relaxed);
            }
            std::memcpy(output+done,arena_[ce.arena]+ce.at+inside,take);
        }
        // Start the next read while this page is playing, including when
        // the current page hit the effect cache and never invoked read().
        hint_effect_page(v,page);
        offset+=take;done+=take;
    }
    return true;
}
bool AudioBank::load_ima_effect(Voice& voice,ImaBlock& encoded,uint32_t offset,unsigned frame){
    const unsigned channels=voice.clip.channels;
    if(encoded.offset!=offset||encoded.cursor.frame>frame){
        encoded.offset=UINT32_MAX;
        const uint8_t* input=nullptr;
        const auto& part=voice.clip.parts[voice.part];
        if(attack_count_&&offset-part.offset<channels*ima_block_bytes){
            const unsigned block=offset/ima_block_bytes;
            unsigned lo=0,hi=attack_count_;
            while(lo<hi){const unsigned mid=(lo+hi)/2;if(attacks_[mid].block<block)lo=mid+1;else hi=mid;}
            if(lo<attack_count_&&attacks_[lo].block==block){
                const unsigned unit=attacks_[lo].unit;
                input=attack_pages_[unit/16]+(unit%16)*ima_block_bytes;
                ++attack_hits_;
                hint_effect_page(voice,offset&~(effect_page_bytes-1));
            }
        }
        if(input)std::memcpy(encoded.data,input,ima_block_bytes);
        else if(!effect_read(voice,offset,encoded.data,ima_block_bytes))return false;
        if(!ima_begin(encoded.cursor,encoded.data,channels)){
            // Блок пришёл искажённым: страницу эффекта заново с карты, один раз.
            ++bad_blocks_;last_bad_file_=base_+offset;
            const uint32_t page=offset&~(effect_page_bytes-1);
            drop_effect_page(page);
            if(forget_)forget_(base_+page,smaller(effect_page_bytes,bytes_-page));
            if(!effect_read(voice,offset,encoded.data,ima_block_bytes))return false;
            if(!ima_begin(encoded.cursor,encoded.data,channels)){
                // Нулевой блок IMA — тишина: отсчёт 0, шаг 0, все полубайты 0.
                ++silenced_blocks_;
                std::memset(encoded.data,0,ima_block_bytes);
                ima_begin(encoded.cursor,encoded.data,channels);
                // Искажённая копия не остаётся в кэшах: следующее проигрывание прочтёт страницу заново.
                drop_effect_page(page);
                if(forget_)forget_(base_+page,smaller(effect_page_bytes,bytes_-page));
            }
        }
        encoded.offset=offset;
        effect_prof_.frames+=ima_frames(channels);++effect_prof_.blocks;
    }
    return encoded.cursor.frame==frame||ima_skip(encoded.cursor,encoded.data,channels,frame-encoded.cursor.frame);
}
void AudioBank::stop_effects(){for(auto& voice:voices_)voice.active=false;}
void AudioBank::stop_group(uint32_t group){if(group)for(auto& v:voices_)if(v.active&&v.clip.group==group)v.active=false;}
void AudioBank::begin_music_part(unsigned part){
    music_.part=part;music_.position=0;file_at_=input_at_=input_bytes_=pcm_at_=pcm_count_=0;validated_=false;
    opus_started_=false;
    if((music_.clip.flags&codec_mask)==flac_music)fx_flac_reset(decoder_);
}
bool AudioBank::advance(Voice& voice){
    if(voice.part==0){voice.part=1;voice.position=0;return true;}
    if(voice.clip.flags&loop){voice.position=0;return true;}
    voice.active=false;return false;
}
bool AudioBank::play(uint32_t descriptor,uint32_t skip){
    Clip clip;if(!lookup(descriptor,clip))return false;
    const unsigned codec=clip.flags&codec_mask;
    if(!clip.parts[0].frames&&!clip.parts[1].frames){
        // Звук целиком на ADPCM-A: прежняя музыка или эффекты группы смолкают, как при любой новой команде.
        if(effect_codec(codec))stop_group(clip.group);else music_.active=false;
        return true;
    }
    if(!effect_codec(codec)){
        music_=Voice{};music_.clip=clip;music_.active=true;begin_music_part(clip.parts[0].frames?0:1);
        if(!(clip.flags&loop)&&skip>=uint64_t(clip.parts[0].frames)+clip.parts[1].frames){music_.active=false;return true;}
        if((clip.flags&loop)&&skip>=clip.parts[0].frames)skip=clip.parts[0].frames+(skip-clip.parts[0].frames)%clip.parts[1].frames;
        if((codec==ima_music||codec==opus_music)&&skip){
            if(music_.part==0&&skip>=clip.parts[0].frames){skip-=clip.parts[0].frames;begin_music_part(1);}
            music_.position=skip;
            if(codec==opus_music)return true;
            const unsigned block_frames=ima_frames(clip.channels);
            file_at_=(skip/block_frames)*ima_block_bytes;
            if(!decode())return false;
            pcm_at_=skip%block_frames;
            return ima_skip(music_cursor_,input_+music_block_at_,clip.channels,pcm_at_);
        }
        // Only the initial handover can request a seek. Consume the same FLAC
        // decoder without sending those past frames to I2S.
        while(skip&&music_.active){
            if(music_.position==music_.clip.parts[music_.part].frames){if(!advance(music_))break;begin_music_part(music_.part);}
            if(pcm_at_==pcm_count_&&!decode())return false;
            unsigned n=smaller(skip,smaller(pcm_count_-pcm_at_,music_.clip.parts[music_.part].frames-music_.position));
            music_.position+=n;pcm_at_+=n;skip-=n;
        }
    }else{
        stop_group(clip.group);unsigned slot=0;
        for(unsigned i=0;i<8;++i){if(!voices_[i].active){slot=i;break;}if(voices_[i].age<voices_[slot].age)slot=i;}
        voices_[slot]=Voice{};auto& v=voices_[slot];v.clip=clip;v.part=clip.parts[0].frames?0:1;v.active=true;v.age=++clock_;
        if(effect_blocks_)effect_blocks_[slot].offset=UINT32_MAX;
        ima_blocks_[slot].offset=UINT32_MAX;
    }
    return true;
}
bool AudioBank::decode(){
    if(!cycles_)return decode_music();
    const uint32_t input=input_cycles_,began=cycles_();
    const bool ok=decode_music();
    const uint32_t elapsed=cycles_()-began,io=input_cycles_-input;
    if(ok){decode_prof_.cycles+=elapsed>io?elapsed-io:0;decode_prof_.frames+=pcm_count_;++decode_prof_.blocks;}
    return ok;
}
bool AudioBank::decode_music(){
    if((music_.clip.flags&codec_mask)==ima_music)return decode_ima();
    const auto& part=music_.clip.parts[music_.part];
    if((music_.clip.flags&codec_mask)==opus_music){
        if(!opus_started_){
            const auto callback=[](void* context,uint32_t at,uint8_t* data,unsigned n){
                return static_cast<AudioBank*>(context)->read(at,data,n);
            };
            // During the initial page read the prefetcher sees the start of
            // this part. Subsequent calls see the Ogg buffer's own cursor.
            if(!opus_.start({this,callback},part.offset,part.bytes,part.frames,music_.clip.channels,music_.position))
                return fail(opus_.error());
            opus_started_=true;
        }
        pcm_at_=0;
        return opus_.decode(decoded_,sizeof decoded_/sizeof *decoded_,pcm_count_)||fail(opus_.error());
    }
    for(unsigned guard=0;guard<10000;++guard){
        uint32_t consumed=input_bytes_-input_at_,produced=2048;auto before=fx_flac_get_state(decoder_);
        auto state=fx_flac_process(decoder_,consumed?input_+input_at_:nullptr,&consumed,decoded_,&produced);input_at_+=consumed;
        if(state==FLAC_ERR)return fail("FLAC DECODE ERROR");
        if(!validated_&&state>=FLAC_END_OF_METADATA){
            if(fx_flac_get_streaminfo(decoder_,FLAC_KEY_SAMPLE_RATE)!=rate||fx_flac_get_streaminfo(decoder_,FLAC_KEY_SAMPLE_SIZE)!=16||
               fx_flac_get_streaminfo(decoder_,FLAC_KEY_N_CHANNELS)!=music_.clip.channels)return fail("FLAC FORMAT");
            validated_=true;
        }
        if(produced){if(produced%music_.clip.channels)return fail("FLAC CHANNEL ALIGNMENT");pcm_at_=0;pcm_count_=produced/music_.clip.channels;return true;}
        if(input_at_==input_bytes_&&file_at_<part.bytes){
            input_bytes_=smaller(sizeof input_,part.bytes-file_at_);input_at_=0;
            if(!read(part.offset+file_at_,input_,input_bytes_))return false;
            file_at_+=input_bytes_;
        }else if(!consumed&&state==before)return fail("FLAC PREMATURE END/STALL");
    }
    return fail("FLAC PROGRESS LIMIT");
}
bool AudioBank::decode_ima(){
    const auto& part=music_.clip.parts[music_.part];
    if(input_at_==input_bytes_){
        input_bytes_=smaller(sizeof input_,part.bytes-file_at_);input_at_=0;
        if(input_bytes_<ima_block_bytes)return fail("IMA PREMATURE END");
        if(!read(part.offset+file_at_,input_,input_bytes_))return false;
        file_at_+=input_bytes_;
    }
    // Кадры блока раскодирует render() по месту смешения (ima_read).
    if(!ima_begin(music_cursor_,input_+input_at_,music_.clip.channels)){
        // Блок пришёл искажённым: заново с карты, один раз; не вышло — блок тишины.
        const uint32_t at=part.offset+file_at_-input_bytes_+input_at_;
        ++bad_blocks_;last_bad_file_=base_+at;
        if(forget_)forget_(base_+at,ima_block_bytes);
        if(!read(at,input_+input_at_,ima_block_bytes))return false;
        if(!ima_begin(music_cursor_,input_+input_at_,music_.clip.channels)){
            ++silenced_blocks_;
            std::memset(input_+input_at_,0,ima_block_bytes);
            ima_begin(music_cursor_,input_+input_at_,music_.clip.channels);
            if(forget_)forget_(base_+at,ima_block_bytes);
        }
    }
    music_block_at_=input_at_;
    input_at_+=ima_block_bytes;pcm_at_=0;pcm_count_=ima_frames(music_.clip.channels);
    return true;
}
bool AudioBank::render(float* output,unsigned frames,float gain,float effect_gain){
    const float fx=effect_gain*(1.0f/32768);
    if(frames>block)return fail("AUDIO MIX BLOCK");
    std::memset(output,0,frames*2*sizeof(float));
    unsigned at=0;
    while(music_.active&&at<frames){
        if(music_.position==music_.clip.parts[music_.part].frames){if(!advance(music_))break;begin_music_part(music_.part);}
        if(pcm_at_==pcm_count_&&!decode())return false;
        unsigned n=smaller(frames-at,smaller(pcm_count_-pcm_at_,music_.clip.parts[music_.part].frames-music_.position));
        unsigned channels=music_.clip.channels;
        if((music_.clip.flags&codec_mask)==ima_music){
            const uint32_t began=cycles_?cycles_():0;
            n=ima_read(music_cursor_,input_+music_block_at_,channels,ima_scratch_,n);
            if(cycles_)decode_prof_.cycles+=cycles_()-began;
            if(!n)return fail("IMA MUSIC STREAM");
            // Тот же отсчёт, что int32 декодера (s*65536), — то же смешение до бита.
            const float k=gain/2147483648.0f;
            const int16_t* s=ima_scratch_;
            for(unsigned i=0;i<n;++i){output[(at+i)*2]+=float(int32_t(s[i*channels])*65536)*k;output[(at+i)*2+1]+=float(int32_t(s[i*channels+channels-1])*65536)*k;}
        }else
        for(unsigned i=0;i<n;++i){output[(at+i)*2]+=decoded_[(pcm_at_+i)*channels]*(gain/2147483648.0f);output[(at+i)*2+1]+=decoded_[(pcm_at_+i)*channels+channels-1]*(gain/2147483648.0f);}
        at+=n;pcm_at_+=n;music_.position+=n;
    }
    for(unsigned voice=0;voice<8;++voice){
        auto& v=voices_[voice];
        const unsigned channels=v.clip.channels;
        const unsigned codec=v.clip.flags&codec_mask;
        const bool ima=codec==ima_effect;
        at=0;
        while(v.active&&at<frames){
            if(v.position==v.clip.parts[v.part].frames){if(!advance(v))break;}
            const auto& part=v.clip.parts[v.part];
            unsigned n=smaller(frames-at,part.frames-v.position);
            const int16_t* samples=effect_;
            const WarmPart* warm=nullptr;
            if(codec==opus_effect)for(unsigned i=0;i<warm_count_;++i)
                if(warm_[i].offset==part.offset&&warm_[i].frames==part.frames&&warm_[i].channels==channels){warm=&warm_[i];break;}
            if(warm){
                const unsigned pos=v.position*channels,within=pos%8192;
                n=smaller(n,(8192-within)/channels);
                samples=warm->pages[pos/8192]+within;warm_frames_+=n;
            }else if(codec==opus_effect){
                if(!effect_decoders_||!effect_blocks_)return fail("SFX BANK NOT RESIDENT");
                if(!v.position){
                    if(!effect_decoders_->play(voice,part.offset-resident_begin_,part.bytes,channels))
                        return fail("OPUS EFFECT START");
                    v.pcm_at=v.pcm_count=0;
                }
                if(v.pcm_at==v.pcm_count){
                    const uint32_t began=cycles_?cycles_():0;
                    if(!effect_decoders_->decode(voice,effect_blocks_[voice].samples,v.pcm_count)||!v.pcm_count)return fail("OPUS EFFECT DECODE");
                    if(cycles_)effect_prof_.cycles+=cycles_()-began;
                    effect_prof_.frames+=v.pcm_count;
                    ++effect_prof_.blocks;
                    v.pcm_at=0;
                }
                n=smaller(n,v.pcm_count-v.pcm_at);
                samples=effect_blocks_[voice].samples+v.pcm_at*channels;
                v.pcm_at+=n;
            }else if(ima){
                auto& encoded=ima_blocks_[voice];
                const unsigned frames_per_block=ima_frames(channels);
                const unsigned within=v.position%frames_per_block;
                const uint32_t offset=part.offset+v.position/frames_per_block*ima_block_bytes;
                if(!load_ima_effect(v,encoded,offset,within))return false;
                n=smaller(n,frames_per_block-within);
                const uint32_t began=cycles_?cycles_():0;
                n=ima_read(encoded.cursor,encoded.data,channels,ima_scratch_,n);
                if(cycles_)effect_prof_.cycles+=cycles_()-began;
                samples=ima_scratch_;
            }else if(!effect_read(v,part.offset+v.position*channels*2,effect_,n*channels*2))return false;
            for(unsigned i=0;i<n;++i){output[(at+i)*2]+=samples[i*channels]*fx;output[(at+i)*2+1]+=samples[i*channels+channels-1]*fx;}
            at+=n;v.position+=n;
        }
    }
    return true;
}
}
