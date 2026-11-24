#include "native_sound.h"
#include <vector>
#include <cstdint>
namespace {mslug::NativeSound driver;struct Event{uint32_t kind,descriptor,clock;};std::vector<Event> events;
void event(unsigned k,uint32_t d,uint32_t c){events.push_back({k,d,c});}}
extern "C" __declspec(dllexport) void native_start(const uint8_t* rom,unsigned bytes){driver.start(rom,bytes,event);driver.reset(false);events.clear();}
extern "C" __declspec(dllexport) void native_command(unsigned v,unsigned clock){driver.command(uint8_t(v),clock);}
extern "C" __declspec(dllexport) void native_advance(unsigned clock){driver.advance(clock);}
extern "C" __declspec(dllexport) unsigned native_gain(){return driver.attenuation();}
extern "C" __declspec(dllexport) unsigned native_actions(Event* out,unsigned capacity){unsigned n=unsigned(events.size());if(n>capacity)n=capacity;for(unsigned i=0;i<n;++i)out[i]=events[i];return n;}
