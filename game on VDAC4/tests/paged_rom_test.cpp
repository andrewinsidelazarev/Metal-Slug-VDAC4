#include "paged_rom.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"PROM test line %d: %s\n",__LINE__,#x);std::abort();}}while(0)
struct Source {
    std::array<uint8_t,8193> bytes{};unsigned reads=0;bool fail=false;
    static bool read(void* p,uint32_t at,uint8_t* out,unsigned count){auto& s=*static_cast<Source*>(p);++s.reads;if(s.fail)return false;CHECK(at<=s.bytes.size()&&count<=s.bytes.size()-at);std::memcpy(out,s.bytes.data()+at,count);return true;}
};
static void pinned_replacement() {
    // First sector pins line zero. A replacement pins line one instead.
    std::array<uint8_t, 8192 + 16 + 8> a{}, b{};
    auto make = [](auto& table, unsigned mask, uint8_t value) {
        table.fill(0xff);
        table[0] = 0; table[1] = 4;  // offset 8192 in units of 8 bytes
        auto* sector = table.data() + 8192;
        std::memset(sector, 0, 16);
        sector[0] = uint8_t(mask);
        for (unsigned i = 1; i < 8; ++i) sector[8+i] = 1;
        std::memset(sector + 16, value, 8);
    };
    make(a, 1, 0x73);
    make(b, 2, 0x9b);
    Source source;
    source.bytes.fill(0x24);
    std::array<uint8_t, 512> memory{};
    mslug::PagedRom rom;
    CHECK(rom.start(memory.data(), 1, 0, 4096*512, {&source,Source::read}, 9));
    CHECK(rom.pin_lines(a.data(), unsigned(a.size())));
    CHECK(rom.read16(4) == 0x7373 && rom.read16(8) == 0x2424);
    CHECK(!rom.pin_lines(b.data(), unsigned(b.size()-1)));
    CHECK(rom.read8(4) == 0x73);
    CHECK(rom.pin_lines(b.data(), unsigned(b.size())));
    CHECK(rom.read16(4) == 0x2424 && rom.read16(8) == 0x9b9b);
    CHECK(rom.read16(7) == 0x249b && rom.read16(15) == 0x9b24);
    CHECK(source.reads == 1);
}

int main(){
    pinned_replacement();
    Source source;for(unsigned i=0;i<source.bytes.size();++i)source.bytes[i]=uint8_t(i*37+(i>>5));
    std::array<uint8_t,4096> memory{};mslug::PagedRom rom;
    CHECK(rom.start(memory.data(),2,0,unsigned(source.bytes.size()),{&source,Source::read},11));
    for(unsigned i=0;i<source.bytes.size()-1;++i)CHECK(rom.read16(i)==unsigned(source.bytes[i])*256+source.bytes[i+1]);
    CHECK(rom.read16(8192)==unsigned(source.bytes[8192])*256+255&&rom.read16(8193)==65535);
    unsigned before=source.reads;CHECK(rom.read16(8190)==unsigned(source.bytes[8190])*256+source.bytes[8191]&&source.reads==before);
    source.fail=true;CHECK(rom.read16(0)==65535&&rom.failed());
    before=source.reads;CHECK(rom.read16(2048)==65535&&rom.read8(2048)==255&&source.reads==before);
    std::puts("PROM words: every byte offset, crossing pages, short tail, cached lookup and failed read passed");
}
