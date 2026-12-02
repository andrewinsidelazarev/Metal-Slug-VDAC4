// SPDX-License-Identifier: MIT
// MSLUG.DAT on the ESP's USB flash drive — optional. Firmware 0.1.175+ finds an app's data file anywhere
// under /SYSTEM/CACHE on the drive (data_open); the game never copies it there, the user does, from a PC.
// The copy is used only when its length and its 2 KiB header equal those of the DAT on the Evo card. Then the
// ESP reads it itself (~1 MB/s, no Z80): sound, PROM pages and the other file reads (ms_read and the asset
// worker), and graphics banks through the second loader in object_gpu.cpp. Without a drive, with another
// copy, or after a failed read (the drive was pulled out) everything goes through the Z80 program as before.
#include "port.h"
#include <atomic>
#include <cstddef>
#include <cstring>

namespace {
void* usb_file=nullptr;
std::atomic<bool> usb_on{false};
std::atomic<uint32_t> usb_reads{0},usb_bytes{0},usb_ms{0},usb_longest{0};
bool usb_api(){
    return ms_core->size>=offsetof(zm_core_t,data_close)+sizeof(ms_core->data_close)&&
           ms_core->data_open&&ms_core->data_read&&ms_core->data_close;
}
}

// The firmware runs data_open/data_read (VFS, FatFs exFAT, the USB drive's driver) on the CALLER's stack: on the
// board a 6 KiB task stack with two 2 KiB headers on it overflowed in data_open (2026-11-27, «stack overflow in
// task zm-app»). Every task that can reach ms_usb_read has a 12 KiB or larger stack in PSRAM, and nothing here
// puts a buffer on the stack.
bool ms_usb_open(uint32_t package_bytes){
    ms_usb_close();
    if(!usb_api()){ms_core->log("MS USB DAT: firmware has no data_open (0.1.165+)");return false;}
    void* file=nullptr;uint32_t size=0;
    const int opened=ms_core->data_open("MSLUG.DAT",&file,&size);
    if(opened!=ZM_OK){ms_core->log("MS USB DAT: none on the USB drive (%d), all reads go through the Z80",opened);return false;}
    constexpr unsigned header_bytes=2048;
    auto* card=static_cast<uint8_t*>(ms_alloc(2*header_bytes));
    if(!card){ms_core->log("MS USB DAT: no memory to compare headers, not used");ms_core->data_close(file);return false;}
    uint8_t* copy=card+header_bytes;uint32_t got=0;
    const uint32_t began=ms_core->millis();
    const bool read=ms_file.read(0,card,header_bytes)&&
                    ms_core->data_read(file,0,copy,header_bytes,&got)==ZM_OK&&got==header_bytes;
    const bool same=read&&size==package_bytes&&!std::memcmp(card,copy,header_bytes);
    ms_core->free(card);
    if(!same){
        ms_core->log("MS USB DAT: another file, not used (bytes %u, card %u, header %s)",
                     unsigned(size),unsigned(package_bytes),read?"differs":"not read");
        ms_core->data_close(file);return false;
    }
    usb_file=file;
    usb_reads.store(0);usb_bytes.store(0);usb_ms.store(0);usb_longest.store(0);
    usb_on.store(true,std::memory_order_release);
    ms_core->log("MS USB DAT: %u bytes, same as the card; reads go to the USB drive (header %u ms)",
                 unsigned(size),unsigned(ms_core->millis()-began));
    return true;
}
bool ms_usb_active(){return usb_on.load(std::memory_order_acquire);}
bool ms_usb_read(uint32_t offset,void* out,unsigned bytes){
    if(!usb_on.load(std::memory_order_acquire))return false;
    const uint32_t began=ms_core->millis();uint32_t got=0;
    const int result=ms_core->data_read(usb_file,offset,out,bytes,&got);
    if(result!=ZM_OK||got!=bytes){
        if(usb_on.exchange(false))
            ms_core->log("MS USB DAT off: read %08X+%u failed (%d, got %u); reads go through the Z80",
                         unsigned(offset),bytes,result,unsigned(got));
        return false;
    }
    const uint32_t ms=ms_core->millis()-began;
    usb_reads.fetch_add(1,std::memory_order_relaxed);usb_bytes.fetch_add(bytes,std::memory_order_relaxed);
    usb_ms.fetch_add(ms,std::memory_order_relaxed);
    uint32_t longest=usb_longest.load(std::memory_order_relaxed);
    while(ms>longest&&!usb_longest.compare_exchange_weak(longest,ms,std::memory_order_relaxed)){}
    return true;
}
void ms_usb_disable(const char* why){
    if(usb_on.exchange(false))ms_core->log("MS USB DAT off: %s; reads go through the Z80",why);
}
void ms_usb_close(){
    usb_on.store(false,std::memory_order_release);
    if(usb_file&&usb_api())ms_core->data_close(usb_file);
    usb_file=nullptr;
}
MsUsbStats ms_usb_stats(){
    return {usb_reads.load(std::memory_order_relaxed),usb_bytes.load(std::memory_order_relaxed),
            usb_ms.load(std::memory_order_relaxed),usb_longest.exchange(0,std::memory_order_relaxed)};
}
