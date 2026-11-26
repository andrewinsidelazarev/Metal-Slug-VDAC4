// SPDX-License-Identifier: MIT
// Модули кода игры MSCODE0..4.ELF (tools/build_cpp_modules.py): каждый при
// загрузке пишет свои функции в общую таблицу ms_funcs; остальное (память вне
// ОЗУ, вход по адресу, ожидание кадра) берёт у приложения через RtApi.
#include "port.h"
#include "ms_rt.h"
#include "ms_imports.h"
#include "module_order.h"
#include <cstddef>
#include <cstdio>
#include <cstring>
namespace {
// Порядок загрузки (tools/build_cpp_modules.py) и таблица модулей (tools/lift_cpp.py) — из одной сборки.
constexpr unsigned boot_order[]={MS_MODULE_BOOT_ORDER};
static_assert(sizeof boot_order/sizeof boot_order[0]==ms::MS_MODULES,"include/module_order.h is stale");
ms::RtApi api;
void* handles[ms::MS_MODULES]{};
bool linked;
static_assert(MS_CODE_RAM_MODULE==ms::MS_MODULES-1&&MS_CODE_RAM_BYTES>0,"MSCODE4 (assets/cpp-iram-functions.txt) is required");
static_assert(MS_CODE_RAM_BYTES<=ZM_CODE_RAM_RESERVED,"MSCODE4 is larger than the code RAM firmware 0.1.158 guarantees");
}
// Самые горячие функции логики (MSCODE4, tools/lift_cpp.py) — во внутреннем ОЗУ ESP, мимо кэша
// команд 16 КБ: в эмуляторе на тех же кадрах −39% промахов кэша команд логики. Нужна прошивка
// 0.1.157+ (ABI minor 19: code_ram, module_open_ex); запасного пути через PSRAM нет. Место просим
// сразу при старте, пока внутреннее ОЗУ не раздроблено.
const char* ms_code_ram_reserve(const zm_core_t* core) {
    if(core->size<offsetof(zm_core_t,module_open_ex)+sizeof(core->module_open_ex)||!core->code_ram||!core->module_open_ex) {
        core->log("MS CODE RAM: firmware 0.1.158+ required (ABI minor 19, code_ram)");
        return "ESP FIRMWARE 0.1.158+ REQUIRED";
    }
    uint32_t granted=0;
    const int result=core->code_ram(MS_CODE_RAM_BYTES,&granted);
    core->log("MS CODE RAM %u bytes: result %d granted %u",unsigned(MS_CODE_RAM_BYTES),result,unsigned(granted));
    if(result==ZM_OK||result==ZM_BUSY) return nullptr;   // ZM_BUSY: кусок уже наш (повторный старт игры)
    static char text[40];
    std::snprintf(text,sizeof text,"ESP CODE RAM %u REFUSED",unsigned(MS_CODE_RAM_BYTES));
    return text;
}
bool ms_module_open(unsigned i) {
    if(i>=ms::MS_MODULES||handles[i]) {ms_error("CODE MODULE SEQUENCE");return false;}
    if(!ms::ms_funcs) {
        // Таблица адресов функций (83 КБ) — в PSRAM: в эмуляторе это +0,6% промахов кэша данных
        // логики, а внутреннее ОЗУ полезнее отдать ОЗУ 68000 (ms_wram_reserve, −20%).
        auto* table=static_cast<void**>(ms_alloc(ms::MS_FUNC_COUNT*sizeof(void*)));
        if(!table) {ms_error("CODE TABLE MEMORY");return false;}
        std::memset(table,0,ms::MS_FUNC_COUNT*sizeof(void*));
        ms_core->log("MS CODE TABLE %u entries in PSRAM",unsigned(ms::MS_FUNC_COUNT));
        ms::ms_funcs=table;ms::ms_register_app(table);
        api=ms::ms_rt_api;api.funcs=table;
    }
    // Имя в кэше ESP (по байтам модуля, include/module_order.h): загрузчик Z80 шлёт MSCODEn.ELF с карты под ним.
    static const char* const cache_names[]={MS_MODULE_CACHE_NAMES};
    static_assert(sizeof cache_names/sizeof cache_names[0]==ms::MS_MODULES,"include/module_order.h: MS_MODULE_CACHE_NAMES is stale");
    const char* name=cache_names[i];
    const void* module=nullptr;int result=0;
    uint32_t placed=0;
    const int opened=i==MS_CODE_RAM_MODULE?
        ms_core->module_open_ex(name,ZM_MODULE_TEXT_INTERNAL,&api,&module,&handles[i],&result,&placed):
        ms_core->module_open(name,&api,&module,&handles[i],&result);
    if(opened!=ZM_OK||result!=1) {
        char error[64];std::snprintf(error,sizeof error,"CODE%u OPEN %d ENTRY %d",i,opened,result);
        ms_error(error);return false;
    }
    if(i==MS_CODE_RAM_MODULE) {
        ms_core->log("MS %s code in %s",name,placed&ZM_MODULE_TEXT_INTERNAL?"internal RAM":"PSRAM");
        if(!(placed&ZM_MODULE_TEXT_INTERNAL)) {ms_error("CODE4 NOT IN INTERNAL RAM");return false;}
    }
    bool all=true;for(unsigned m=0;m<ms::MS_MODULES;++m)all&=handles[m]!=nullptr;
    if(all) {
        for(unsigned k=0;k<ms::MS_FUNC_COUNT;++k) if(!ms::ms_funcs[k]) {
            char error[64];std::snprintf(error,sizeof error,"CODE TABLE HOLE %u",k);ms_error(error);return false;
        }
        linked=true;
    }
    return true;
}
void ms_modules_close() {
    for(unsigned i=0;i<ms::MS_MODULES;++i) {
        if(handles[i]) ms_core->module_close(handles[i]);
        handles[i]=nullptr;
    }
    if(ms::ms_funcs) {ms_core->free(ms::ms_funcs);ms::ms_funcs=nullptr;}
    linked=false;
}
// Старый исполнитель 68000 (native_exec.c) остаётся в сборке только ради
// общих переменных; кода по адресам у него нет.
extern "C" void (*ms_native_lookup(uint32_t))(void) {return nullptr;}
