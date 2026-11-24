// SPDX-License-Identifier: MIT
// Controlled CPU0 scheduling regression on FreeRTOS. The service task models
// one bounded, lower-priority firmware job arriving per logic time slice.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_freertos_hooks.h"
#include "esp_timer.h"
#include "core0_idle.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace {
mslug::Core0Idle shared;
zm_core_t core{};
TaskHandle_t service_handle;
bool candidate;
std::atomic<unsigned> idle_last{0}, longest{0}, visits{0}, requests{0}, windows{0};

uint32_t millis(){return esp_timer_get_time()/1000;}
void sleep_ms(uint32_t duration){vTaskDelay(pdMS_TO_TICKS(duration));}

bool observe_idle(){
    const unsigned now=xTaskGetTickCount();
    const unsigned last=idle_last.load(std::memory_order_relaxed);
    if(last!=now){
        const unsigned gap=now-last;
        if(gap>longest.load(std::memory_order_relaxed))longest.store(gap,std::memory_order_relaxed);
        idle_last.store(now,std::memory_order_relaxed);
        visits.fetch_add(1,std::memory_order_relaxed);
    }
    return true;
}
void service(void*){
    for(;;){
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        // Can be interrupted at any point. One request takes at most a tick
        // of CPU once scheduled. A subsequent pending request wakes it again.
        const auto tick=xTaskGetTickCount();
        while(xTaskGetTickCount()==tick){}
    }
}
void peer(void* id){
    const unsigned role=static_cast<unsigned>(reinterpret_cast<uintptr_t>(id));
    for(;;){
        if(candidate)shared.join(core,role);
        sleep_ms(role==mslug::Core0Idle::audio?6:3);
    }
}
void logic(void*){
    unsigned began=millis(),last_yield=began;
    shared.reset(began);
    for(;;){
        const unsigned now=millis();
        if(candidate && shared.due(now)){
            shared.pause(core,now);
            windows.fetch_add(1,std::memory_order_relaxed);
        }
        if(now-last_yield>=20){
            xTaskNotifyGive(service_handle);
            requests.fetch_add(1,std::memory_order_relaxed);
            sleep_ms(1);
            last_yield=millis();
        }
    }
}
}
extern "C" void run_idle0_pressure(bool fixed){
    candidate=fixed;core.millis=millis;core.delay=sleep_ms;
    idle_last.store(xTaskGetTickCount());
    if(esp_register_freertos_idle_hook_for_cpu(observe_idle,0)!=ESP_OK)std::abort();
    if(xTaskCreatePinnedToCore(service,"service",3072,nullptr,2,&service_handle,0)!=pdPASS ||
       xTaskCreatePinnedToCore(peer,"audio",3072,reinterpret_cast<void*>(mslug::Core0Idle::audio),5,nullptr,0)!=pdPASS ||
       xTaskCreatePinnedToCore(peer,"assets",3072,reinterpret_cast<void*>(mslug::Core0Idle::assets),4,nullptr,0)!=pdPASS ||
       xTaskCreatePinnedToCore(logic,"logic",3072,nullptr,3,nullptr,0)!=pdPASS)std::abort();
    for(unsigned i=0;i<10;++i){
        sleep_ms(1000);
        const unsigned gap=xTaskGetTickCount()-idle_last.load();
        std::printf("CPU0 pressure fixed=%u second=%u requests=%u windows=%u idleTicks=%u currentGapMs=%u maxGapMs=%u\n",
                    fixed,i+1,requests.load(),windows.load(),visits.load(),gap,longest.load());
        std::fflush(stdout);
    }
    std::puts("CPU0 pressure complete");std::fflush(stdout);
    for(;;)sleep_ms(1000);
}
