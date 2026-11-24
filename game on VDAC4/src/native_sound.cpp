// SPDX-License-Identifier: MIT
#include "native_sound.h"
#include "audio_events.h"
namespace mslug {
#include "native_sound_controls.h"
void NativeSound::start(const uint8_t* rom,unsigned bytes,Event event){
    auto pointer=[&](unsigned at)->uint32_t{
        if(!rom||at>=bytes||bytes-at<3)return 0;
        const uint32_t value=rom[at]|(uint32_t(rom[at+1])<<8)|(uint32_t(rom[at+2])<<16);
        return value<bytes?value:0;
    };
    for(unsigned group=0;group<17;++group){
        const unsigned table=pointer(0x84+group*4);
        for(unsigned i=0;i<224;++i)descriptors_[group][i]=table?pointer(table+i*4):0;
    }
    for(unsigned i=0;i<224;++i)fade_steps_[i]=rom&&i&&0x1500+i<bytes?rom[0x1500+i]:0;
    event_=event;reset(true);
}
void NativeSound::reset(bool bios){bios_=bios;prefix_=reply_=attenuation_=fade_pending_=0;stop_group_=false;clock_=fade_at_=fade_period_=0;fade_up_=true;}
void NativeSound::emit(unsigned kind,uint32_t descriptor){if(event_){
    event_(kind,descriptor,clock_);
    // Эти записи M1 выполняет в первые 15 отсчётов эффекта (0,27 мс),
    // внутри одного выходного блока PCM. Декодера инструкций не требуется.
    if(kind==MS_AUDIO_EFFECT)for(const auto& c:native_controls)if(c.descriptor==descriptor)event_(c.kind,c.group,clock_+c.sample);
}}
void NativeSound::fade(unsigned speed,bool up){
    fade_up_=up;
    // В M1 режим 0 восстанавливает полную громкость на ближайшем тике;
    // это не симметричное затуханию постепенное нарастание.
    if(!up){attenuation_=0;fade_at_=fade_period_=0;return;}
    // Таблица периода драйвера, переведённая в отсчёты 55555 Гц.
    unsigned step=unsigned(fade_steps_[speed])*16;
    // M1 меняет громкость Q8 по Timer A каждые 333 отсчёта. step —
    // изменение Q8, а не период в отсчётах (их смешение ускоряло fade).
    fade_period_=step?(333u*256+step/2)/step:0;
    if(!fade_period_){attenuation_=up?255:0;fade_at_=0;return;}
    fade_at_=clock_+fade_period_;
}
void NativeSound::advance(uint32_t now){
    clock_=now;
    if(fade_period_&&int32_t(now-fade_at_)>=0){
        unsigned steps=(now-fade_at_)/fade_period_+1;
        fade_at_+=steps*fade_period_;
        if(fade_up_)attenuation_=uint8_t(steps>=255-attenuation_?255:attenuation_+steps);
        else attenuation_=uint8_t(steps>=attenuation_?0:attenuation_-steps);
        if(attenuation_==(fade_up_?255:0))fade_period_=0;
    }
}
void NativeSound::command(uint8_t value,uint32_t now){
    advance(now);
    if(value==1){reply_=1;emit(MS_AUDIO_STOP_MUSIC,0);emit(MS_AUDIO_STOP_EFFECTS,0);return;}
    if(value==3){bool b=bios_;reset(b);clock_=now;emit(MS_AUDIO_STOP_MUSIC,0);emit(MS_AUDIO_STOP_EFFECTS,0);return;}
    if(bios_)return;
    if(value<0x20){
        if(value!=0x0f)prefix_=value;
        switch(value){
        case 2:fade(fade_pending_,false);fade_pending_=0;emit(MS_AUDIO_MUSIC,0x24de);break;
        case 4:emit(MS_AUDIO_STOP_MUSIC,0);emit(MS_AUDIO_STOP_EFFECTS,0);break;
        case 5:emit(MS_AUDIO_STOP_MUSIC,0);break;
        case 6:emit(MS_AUDIO_STOP_EFFECTS,0);break;
        case 0x0c:stop_group_=true;break;
        case 0x0f:emit(MS_AUDIO_EFFECT,0x24f7);break;
        default:break;
        }
        return;
    }
    unsigned index=value-0x20;
    if(prefix_>=0x10){
        if(stop_group_){stop_group_=false;emit(MS_AUDIO_STOP_GROUP,(unsigned(prefix_)<<8)|value);return;}
        uint32_t descriptor=descriptors_[1+prefix_-0x10][index];
        if(descriptor)emit(MS_AUDIO_EFFECT,descriptor);
    }else switch(prefix_){
    case 0:{uint32_t descriptor=descriptors_[0][index];
        if(descriptor){fade(fade_pending_,false);fade_pending_=0;emit(MS_AUDIO_MUSIC,descriptor);}break;}
    case 9:fade_pending_=uint8_t(index);break;
    case 10:fade(index,true);break;
    case 11:fade(index,false);break;
    default:break;
    }
}
}
