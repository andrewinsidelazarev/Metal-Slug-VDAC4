// SPDX-License-Identifier: MIT
#include "adpcm_a_player.h"
#include <cstring>
namespace mslug {
void AdpcmAPlayer::render(int32_t* out,unsigned count){
    for(unsigned i=0;i<count;++i){
        // ym2610::clock_fm_and_adpcm: ADPCM-A на каждом цикле огибающей (1 из 3).
        if(phase_==2){engine_.clock(0x3f);dirty_=true;}
        if(++phase_==3)phase_=0;
        if(dirty_){ymfm::ymfm_output<2> o;o.clear();engine_.output(o,0x3f);last_[0]=o.data[0];last_[1]=o.data[1];dirty_=false;}
        out[2*i]=last_[0];out[2*i+1]=last_[1];
    }
}

AdpcmAMixer::AdpcmAMixer(){std::memset(map_,0xff,sizeof map_);player_.source(fetch,this);}
void AdpcmAMixer::memory(unsigned part,uint8_t* memory,unsigned bytes){
    if(part>=parts)return;
    part_[part]=memory;part_slots_[part]=memory?bytes/block_bytes:0;
    slots_=0;for(unsigned p=0;p<parts;++p)slots_+=part_slots_[p];
    if(slots_>256)slots_=256;
    reset();
}
uint8_t* AdpcmAMixer::slot_data(unsigned slot){
    for(unsigned p=0;p<parts;++p){if(slot<part_slots_[p])return part_[p]+slot*block_bytes;slot-=part_slots_[p];}
    return nullptr;
}
void AdpcmAMixer::reset(){
    std::memset(map_,0xff,sizeof map_);
    for(auto& s:slot_)s=Slot{};
    player_.reset();head_=tail_=0;std::memset(regs_,0,sizeof regs_);holding_=false;
    for(auto& c:channel_)c=Channel{};
    prev_[0]=prev_[1]=cur_[0]=cur_[1]=0;acc_=0;buf_at_=buf_count_=0;
}
bool AdpcmAMixer::push(unsigned reg,uint8_t value){
    if(reg>=0x30)return true;
    if(head_-tail_==queue)return false;
    queue_[head_%queue]={uint8_t(reg),value};++head_;return true;
}
uint8_t AdpcmAMixer::fetch(void* context,uint32_t address){
    auto& m=*static_cast<AdpcmAMixer*>(context);
    address&=rom_bytes-1;uint16_t slot=m.map_[address/block_bytes];
    if(slot==none){++m.misses_;return 0x80;}
    return m.slot_data(slot)[address%block_bytes];
}
// Блок нельзя вытеснить, если он входит в сэмпл, звучащий на каком-либо
// канале, или в сэмпл, который сейчас загружается (first..last).
bool AdpcmAMixer::protected_block(uint32_t block,uint32_t now_ms,uint32_t first,uint32_t last)const{
    if(block>=first&&block<=last)return true;
    for(const auto& c:channel_)if(block>=c.first&&block<=c.last&&int32_t(now_ms-c.until)<0)return true;
    return false;
}
// Блоки first..last в кэше? Недостающие запрашиваются; готовые копируются в
// места, не занятые звучащими сэмплами, — самые давние по использованию.
bool AdpcmAMixer::resident(uint32_t first,uint32_t last,uint32_t now_ms,uint32_t busy_ms){
    bool all=true;++clock_;
    // Не больше 4 новых запросов за вызов: кэш блоков общий с графикой.
    unsigned requested=0;
    for(uint32_t b=first;b<=last&&b<rom_blocks;++b){
        uint16_t slot=map_[b];
        if(slot!=none){slot_[slot].used=clock_;continue;}
        // Сначала запрос (уже прочитанный блок отвечает «готов»), потом данные;
        // ждущих чтения — не больше 4 за вызов.
        int state=requested<4&&source_.request?source_.request(source_.context,b):0;
        const uint8_t* data=state==2&&source_.view?source_.view(source_.context,b):nullptr;
        if(!data){if(state==1)++requested;++wait_unread_;all=false;continue;}
        unsigned victim=slots_;
        for(unsigned i=0;i<slots_;++i){auto& s=slot_[i];
            if(s.block==none){victim=i;break;}
            if(s.used==clock_||protected_block(s.block,now_ms,first,last))continue;
            if(victim==slots_||int32_t(s.used-slot_[victim].used)<0)victim=i;}
        if(victim==slots_){++wait_full_;all=false;continue;}   // всё занято звучащими сэмплами
        auto& s=slot_[victim];if(s.block!=none)map_[s.block]=none;
        std::memcpy(slot_data(victim),data,block_bytes);
        s.block=uint16_t(b);s.used=clock_;map_[b]=uint16_t(victim);++loads_;copied_=true;
    }
    return all;
}
void AdpcmAMixer::pump(uint32_t now_ms){
    while(tail_!=head_){
        const Write w=queue_[tail_%queue];
        // Включение каналов: их сэмплы должны быть в памяти до первого такта.
        if(w.reg==0x00&&!(w.value&0x80)&&(w.value&0x3f)){
            bool ready=true;
            for(unsigned ch=0;ch<6;++ch)if(w.value>>ch&1){
                uint32_t start=uint32_t(regs_[0x18+ch]<<8|regs_[0x10+ch])<<8;
                uint32_t end=(uint32_t(regs_[0x28+ch]<<8|regs_[0x20+ch])<<8)|0xff;
                if(end<start)end=start;
                // Время звучания: 2 отсчёта на байт при 18518 Гц (+50 мс запаса).
                uint32_t busy=uint32_t((uint64_t(end-start+1)*2*1000)/18518)+50;
                bool ok=resident(start/block_bytes,end/block_bytes,now_ms,busy);
                // Скопированное отпускаем и сразу запрашиваем недостающее заново.
                if(!ok&&copied_&&source_.renew){copied_=false;source_.renew(source_.context);ok=resident(start/block_bytes,end/block_bytes,now_ms,busy);}
                if(!ok)ready=false;
            }
            if(!ready){
                if(!holding_){holding_=true;hold_since_=now_ms;}
                if(now_ms-hold_since_<200)return;   // ждём данные, порядок записей сохраняется
                ++timeouts_;
            }
            if(holding_){held_total_+=now_ms-hold_since_;holding_=false;}
        }
        if(w.reg==0x00){
            for(unsigned ch=0;ch<6;++ch)if(w.value>>ch&1){
                if(w.value&0x80){channel_[ch]=Channel{};continue;}   // выключение канала
                uint32_t start=uint32_t(regs_[0x18+ch]<<8|regs_[0x10+ch])<<8;
                uint32_t end=(uint32_t(regs_[0x28+ch]<<8|regs_[0x20+ch])<<8)|0xff;if(end<start)end=start;
                channel_[ch]={start/block_bytes,end/block_bytes,now_ms+uint32_t((uint64_t(end-start+1)*2*1000)/18518)+50};
            }
        }
        regs_[w.reg]=w.value;player_.write(w.reg,w.value);++tail_;
    }
}
void AdpcmAMixer::render(float* output,unsigned frames,float gain){
    const float k=gain*(1.0f/32768);
    // 55555 -> 44100: на каждый выходной отсчёт acc_ растёт на 55555; когда
    // acc_ >= 44100, берётся следующий входной отсчёт. Между двумя соседними
    // входами — линейная интерполяция. Входы считаются порциями по 64 (~1 мс).
    for(unsigned i=0;i<frames;++i){
        while(acc_>=44100u){
            acc_-=44100u;
            if(buf_at_==buf_count_){player_.render(input_,64);buf_count_=64;buf_at_=0;}
            prev_[0]=cur_[0];prev_[1]=cur_[1];cur_[0]=input_[2*buf_at_];cur_[1]=input_[2*buf_at_+1];++buf_at_;
        }
        float t=float(acc_)*(1.0f/44100.0f);
        output[2*i]+=(float(prev_[0])+float(cur_[0]-prev_[0])*t)*k;
        output[2*i+1]+=(float(prev_[1])+float(cur_[1]-prev_[1])*t)*k;
        acc_+=55555u;
    }
}
}
