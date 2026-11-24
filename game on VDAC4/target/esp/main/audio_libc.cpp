// SPDX-License-Identifier: MIT
#include "port.h"
#include <cstring>

namespace {
struct alignas(8) Allocation {size_t bytes;};
}

extern "C" void* malloc(size_t size){
    if(size>SIZE_MAX-sizeof(Allocation))return nullptr;
    auto* block=static_cast<Allocation*>(ms_alloc(size+sizeof(Allocation)));
    if(!block)return nullptr;
    block->bytes=size;
    return block+1;
}

extern "C" void free(void* pointer){
    if(pointer)ms_core->free(static_cast<Allocation*>(pointer)-1);
}

extern "C" void* realloc(void* pointer,size_t size){
    if(!pointer)return malloc(size);
    if(!size){free(pointer);return nullptr;}
    const size_t previous=(static_cast<Allocation*>(pointer)-1)->bytes;
    if(size<=previous)return pointer;
    void* next=malloc(size);
    if(next){std::memcpy(next,pointer,previous);free(pointer);}
    return next;
}

extern "C" void* calloc(size_t count,size_t size){
    if(size&&count>SIZE_MAX/size)return nullptr;
    const size_t bytes=count*size;
    void* memory=malloc(bytes);
    if(memory)std::memset(memory,0,bytes);
    return memory;
}