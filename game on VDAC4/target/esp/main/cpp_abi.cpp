// SPDX-License-Identifier: MIT
// A tracked arena avoids firmware C++ ABI dependencies and guarantees that
// unloading releases every nested allocation.
#include "port.h"
#include <new>
#include <cstddef>
// Public firmware exports memcpy but not memmove. Texture compaction overlaps;
// volatile byte accesses keep GCC from replacing this body with a library call.
extern "C" void* memmove(void* destination,const void* source,size_t bytes) {
    auto* out=static_cast<volatile unsigned char*>(destination);
    auto* in=static_cast<const volatile unsigned char*>(source);
    if(out<in){for(size_t i=0;i<bytes;++i)out[i]=in[i];}
    else if(out>in){while(bytes){--bytes;out[bytes]=in[bytes];}}
    return destination;
}
// Xtensa's byte-swap builtin lowers to this libgcc call. The public firmware
// does not export it; volatile operands prevent folding its body back to itself.
extern "C" unsigned __bswapsi2(unsigned value) {
    volatile unsigned v=value;
    return (v>>24)|((v>>8)&0xff00u)|((v<<8)&0xff0000u)|(v<<24);
}
namespace {
constexpr size_t capacity=24576;
unsigned char* arena;
size_t used;
[[noreturn]] void panic(const char* text) {
    ms_error(text);
    __builtin_trap(); // Same fail-stop contract as exception-free C++ allocation.
}
}
bool ms_cpp_open() {
    arena=static_cast<unsigned char*>(ms_alloc(capacity));used=0;
    return arena!=nullptr;
}
unsigned ms_cpp_used() {return unsigned(used);}
void* operator new(size_t bytes) {
    size_t aligned=(bytes+15)&~size_t(15);
    // Арена открывается при первом new; память ms_alloc освобождается
    // вместе с приложением.
    if(!arena&&!ms_cpp_open()) panic("CPP ARENA MEMORY");
    if(bytes>capacity||aligned>capacity-used) panic("CPP ARENA LIMIT");
    void* result=arena+used;used+=aligned;return result;
}
void* operator new[](size_t bytes) {return ::operator new(bytes);}
void operator delete(void*) noexcept {}
void operator delete[](void*) noexcept {}
void operator delete(void*,size_t) noexcept {}
void operator delete[](void*,size_t) noexcept {}
namespace std {
[[noreturn]] void __throw_length_error(const char*) {panic("UNSUPPORTED C++ SIZE");}
}
