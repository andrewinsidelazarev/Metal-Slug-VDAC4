// SPDX-License-Identifier: MIT
// Preserve every YM write/sample boundary, while CPU1 synthesizes in parallel
// with the 68000/Z80 timer model on CPU0. The existing asset task is the consumer.
#include "port.h"
#include <cstddef>
extern "C" {
void ms_chip_init(const uint8_t* const*,const size_t*,int);
void ms_chip_shutdown();
void ms_chip_reset();
void ms_chip_write(int,uint8_t);
uint8_t ms_chip_read(int);
void ms_chip_generate(int16_t*,size_t);
}
namespace {
enum {Write,Generate,Reset};
struct Job {int16_t* output;uint32_t count;uint8_t type,port,value;};
constexpr unsigned capacity=512;
Job jobs[capacity]{};
std::atomic<uint32_t> head{0},tail{0};
std::atomic<bool> parallel{false};
std::atomic<uint32_t> wait_until{0};
std::atomic<bool> waiting{false};
void* complete;
void wait_for(uint32_t end) {
    wait_until.store(end,std::memory_order_relaxed);waiting.store(true,std::memory_order_release);
    while(int32_t(end-tail.load(std::memory_order_acquire))>0){ms_assets.wake();ms_core->signal_wait(complete,10);}
    waiting.store(false,std::memory_order_release);
}
void push(Job job) {
    uint32_t next=head.load(std::memory_order_relaxed);
    while(next-tail.load(std::memory_order_acquire)==capacity)wait_for(tail.load()+1);
    jobs[next&(capacity-1)]=job;head.store(next+1,std::memory_order_release);ms_assets.wake();
}
}
bool ms_audio_parallel() {
    complete=ms_core->signal_create();if(!complete){ms_error("AUDIO SYNC MEMORY");return false;}
    head=tail=0;waiting=false;parallel.store(true,std::memory_order_release);return true;
}
bool ms_audio_worker(void*) {
    if(!parallel.load(std::memory_order_acquire))return false;
    uint32_t at=tail.load(std::memory_order_relaxed);
    if(at==head.load(std::memory_order_acquire))return false;
    Job job=jobs[at&(capacity-1)];
    if(job.type==Write)ms_chip_write(job.port,job.value);
    else if(job.type==Generate)ms_chip_generate(job.output,job.count);
    else ms_chip_reset();
    tail.store(at+1,std::memory_order_release);
    if(waiting.load(std::memory_order_acquire)&&at+1==wait_until.load())ms_core->signal_give(complete);
    return true;
}
extern "C" void ym2610_fence() {
    if(!parallel.load(std::memory_order_acquire))return;
    uint32_t end=head.load(std::memory_order_acquire);
    wait_for(end);
}
extern "C" void ym2610_init(const uint8_t* const* v,const size_t* sizes,int count) {ms_chip_init(v,sizes,count);}
extern "C" void ym2610_reset() {if(parallel.load())push({nullptr,0,Reset,0,0});else ms_chip_reset();}
extern "C" void ym2610_write(int port,uint8_t value) {if(parallel.load())push({nullptr,0,Write,uint8_t(port),value});else ms_chip_write(port,value);}
extern "C" uint8_t ym2610_read(int port) {ym2610_fence();return ms_chip_read(port);}
extern "C" void ym2610_generate(int16_t* out,size_t count) {if(parallel.load())push({out,uint32_t(count),Generate,0,0});else ms_chip_generate(out,count);}
extern "C" void ym2610_shutdown() {ym2610_fence();parallel.store(false,std::memory_order_release);ms_chip_shutdown();}
