// SPDX-License-Identifier: MIT
#include "ft_commands.h"
#include <cstring>
namespace mslug {
bool FtCommands::start(FtCommandIo io) {
    io_=io;
    pending_count_=0;failed_=false;fence_stats_={};
    if(!io_.read||!io_.write||!io_.millis||!io_.yield||!io_.alive||!io_.read(io_.context,0x3020fc,&write_)||(write_&3)||write_>4095)return false;
    return fence();
}
bool FtCommands::push(const uint32_t* words,unsigned count) {
    if(failed_)return false;
    while(count){unsigned n=batch_words-pending_count_;if(n>count)n=count;
        std::memcpy(pending_+pending_count_,words,n*4);pending_count_+=n;words+=n;count-=n;
        if(pending_count_==batch_words&&!flush())return false;
    }
    return true;
}
bool FtCommands::flush(){
    if(failed_)return false;
    if(pending_count_&&!send(pending_,pending_count_)){failed_=true;return false;}
    pending_count_=0;return true;
}
bool FtCommands::send(const uint32_t* words,unsigned count) {
    uint32_t began=io_.millis(io_.context);
    while(count&&io_.alive(io_.context)) {
        // A sampled consumer pointer gives a conservative amount of free
        // space until we publish another packet. External INFLATE uses the
        // same FIFO and hands back both pointers through resync().
        unsigned room=((read_-write_-4)&4095)/4;
        if(room<count){
            if(!io_.read(io_.context,0x3020f8,&read_)||read_>4095||(read_&3))return false;
            room=((read_-write_-4)&4095)/4;
        }
        if(!room){if(io_.millis(io_.context)-began>2000)return false;io_.yield(io_.context);continue;}
        const unsigned n=count<room?count:room;
        const unsigned tail=(4096-write_)/4;
        const unsigned first=n<tail?n:tail;
        if(!io_.write(io_.context,0x308000+write_,words,first))return false;
        if(first<n&&!io_.write(io_.context,0x308000,words+first,n-first))return false;
        // Publish only after both physical ranges have been written.
        const uint32_t next=(write_+n*4)&4095;
        if(!io_.write(io_.context,0x3020fc,&next,1))return false;
        write_=next;
        words+=n;count-=n;began=io_.millis(io_.context);
    }
    return !count;
}
bool FtCommands::copy(uint32_t destination,uint32_t source,unsigned bytes) {
    if((destination|source|bytes)&3||destination>0x300000||bytes>0x300000-destination||source>0x300000||bytes>0x300000-source)return false;
    uint32_t command[]={0xffffff1d,destination,source,bytes};return push(command,4);
}
bool FtCommands::zero(uint32_t destination,unsigned bytes){
    if((destination|bytes)&3||destination>0x300000||bytes>0x300000-destination)return false;
    if(!bytes)return true;
    const uint32_t command[]={0xffffff1c,destination,bytes};return push(command,3);
}
bool FtCommands::write_memory(uint32_t destination,const uint32_t* words,unsigned bytes){
    if(!words||((destination|bytes|uintptr_t(words))&3)||destination>0x300000||bytes>0x300000-destination)return false;
    if(!bytes)return true;
    const uint32_t command[]={0xffffff1a,destination,bytes};return push(command,3)&&push(words,bytes/4);
}
bool FtCommands::begin(){uint32_t command=dlstart_code;return push(&command,1);}
bool FtCommands::words(const uint32_t* data,unsigned count){return data&&push(data,count);}
bool FtCommands::append(uint32_t source,unsigned bytes,int x_q4,int y_q4){
    if((source|bytes)&3||!bytes||source>0x300000||bytes>0x300000-source||x_q4<-65536||x_q4>65535||y_q4<-65536||y_q4>65535)return false;
    uint32_t command[]={0x2b000000u|(uint32_t(x_q4)&0x1ffff),0x2c000000u|(uint32_t(y_q4)&0x1ffff),0xffffff1e,source,bytes};
    return push(command,5);
}
bool FtCommands::load_identity(){const uint32_t code=identity_code;return push(&code,1);}
bool FtCommands::translate(int32_t x,int32_t y){const uint32_t words[]={translate_code,uint32_t(x),uint32_t(y)};return push(words,3);}
bool FtCommands::scale(int32_t x,int32_t y){
    if(!x||!y)return false;
    const uint32_t words[]={scale_code,uint32_t(x),uint32_t(y)};return push(words,3);
}
bool FtCommands::rotate(uint16_t angle){const uint32_t words[]={0xffffff29,angle};return push(words,2);}
bool FtCommands::set_matrix(){const uint32_t code=matrix_code;return push(&code,1);}
bool FtCommands::swap(bool reset_translation){
    // Как в R-Type VDAC4: готовый скрытый кадр принимается через LINE.
    // CMD_SWAP всегда ставит FRAME=2 и добавляет ожидание виртуальной VSync.
    // publish() BL616 сбрасывает DL до публикации REG_CMD_READ; fence()
    // поэтому гарантирует, что DISPLAY уже записан в RAM_DL.
    uint32_t command[]={0x2b000000,0x2c000000,0};
    if(!push(command+(reset_translation?0:2),reset_translation?3:1)||!fence())return false;
    uint32_t line=1;
    if(!io_.write(io_.context,0x302054,&line,1)){failed_=true;return false;}
    return true;
}
bool FtCommands::kick(){return flush();}
bool FtCommands::resync() {
    // Evo acknowledges INFLATE only after the FIFO drains and GETPTR succeeds.
    uint32_t external=0,read=0;
    if(failed_||pending_count_||!io_.read||
       !io_.read(io_.context,0x3020fc,&external)||external>4095||(external&3)||
       !io_.read(io_.context,0x3020f8,&read)||read!=external){
        failed_=true;
        return false;
    }
    read_=write_=external;
    return true;
}
bool FtCommands::recover(Recovery& seen,bool reset) {
    seen={};
    if(!io_.read||!io_.write)return false;
    // Nothing of ours is queued: the transfer runs under the producer lock.
    pending_count_=0;failed_=false;
    auto pointers=[&](){
        return io_.read(io_.context,0x3020f8,&seen.read)&&io_.read(io_.context,0x3020fc,&seen.write);
    };
    const uint32_t began=io_.millis(io_.context);
    for(bool first=true;;first=false){
        if(!pointers()){failed_=true;return false;}
        if(first){seen.failed_read=seen.read;seen.failed_write=seen.write;}
        // An abandoned stream leaves BL616 inside its command, waiting for
        // data, with an empty ring: READ==WRITE does not mean it is idle.
        if(reset)break;
        const bool sane=seen.read<=4095&&!(seen.read&3)&&seen.write<=4095&&!(seen.write&3);
        if(sane&&seen.read==seen.write){read_=write_=seen.write;return true;}
        // REG_CMD_READ 0xFFF is a coprocessor fault: it never drains by itself.
        if(!sane||io_.millis(io_.context)-began>=drain_ms||!io_.alive(io_.context))break;
        io_.yield(io_.context);
    }
    seen.reset=true;
    const uint32_t hold=1,zero=0;
    if(!io_.write(io_.context,0x302020,&hold,1)||!io_.write(io_.context,0x3020f8,&zero,1)||
       !io_.write(io_.context,0x3020fc,&zero,1)||!io_.write(io_.context,0x302100,&zero,1)||
       !io_.write(io_.context,0x302020,&zero,1)){failed_=true;return false;}
    read_=write_=0;
    const uint32_t released=io_.millis(io_.context);
    for(;;){
        if(!pointers()){failed_=true;return false;}
        if(!seen.read&&!seen.write)return true;
        if(io_.millis(io_.context)-released>=drain_ms||!io_.alive(io_.context)){failed_=true;return false;}
        io_.yield(io_.context);
    }
}
bool FtCommands::fence() {
    if(!flush())return false;
    const uint32_t began=io_.millis(io_.context);
    uint32_t last_progress=began;
    unsigned quick_polls=8;
    while(io_.alive(io_.context)) {
        const uint32_t previous=read_;
        if(!io_.read(io_.context,0x3020f8,&read_)||read_>4095||(read_&3))return false;
        const uint32_t now=io_.millis(io_.context);
        if(read_==write_){
            const unsigned elapsed=now-began;
            ++fence_stats_.calls;
            fence_stats_.wait_ms+=elapsed;
            if(elapsed>fence_stats_.max_ms)fence_stats_.max_ms=elapsed;
            return true;
        }
        // Only one FIFO producer is active. A moving read pointer is
        // progress through this finite packet even on a long RAM_G update.
        if(previous!=read_)last_progress=now;
        else if(now-last_progress>2000)return false;
        // BL616 runs independently. A short packet often finishes between
        // LINK reads; avoid rounding that wait up to an entire RTOS tick.
        // Longer operations still yield, with the same finite timeout.
        if(quick_polls){--quick_polls;continue;}
        io_.yield(io_.context);
    }
    return false;
}
}
