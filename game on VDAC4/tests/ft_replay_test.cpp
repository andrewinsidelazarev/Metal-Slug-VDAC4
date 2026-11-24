// Replay prepared-resource plane-copy commands with the real BL616 processor.
#include "ft_commands.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
extern "C" {void sim_init(int);void sim_write(uint32_t,const uint8_t*,uint32_t);void sim_read(uint32_t,uint8_t*,uint32_t);int sim_poll(int);}
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"FT replay line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
std::vector<uint8_t> read(const std::filesystem::path& path){std::ifstream f(path,std::ios::binary|std::ios::ate);CHECK(f);auto n=size_t(f.tellg());std::vector<uint8_t> b(n);f.seekg(0);f.read(reinterpret_cast<char*>(b.data()),n);CHECK(size_t(f.gcount())==n);return b;}
struct Io {
    unsigned ticks=0,writes=0;
    static bool read(void*,uint32_t at,uint32_t* value){sim_read(at,reinterpret_cast<uint8_t*>(value),4);return true;}
    static bool write(void* p,uint32_t at,const uint32_t* data,unsigned n){++static_cast<Io*>(p)->writes;sim_write(at,reinterpret_cast<const uint8_t*>(data),n*4);return true;}
    static uint32_t millis(void* p){return static_cast<Io*>(p)->ticks/100;}
    static void yield(void* p){++static_cast<Io*>(p)->ticks;sim_poll(256);}
    static bool alive(void*){return true;}
};
void save(const std::string& path,const void* p,unsigned bytes){std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(p),bytes);CHECK(f);}
int main(int argc,char** argv){
    CHECK(argc==3);std::filesystem::path input=argv[1],output=argv[2];std::filesystem::create_directories(output);
    for(const auto& entry:std::filesystem::directory_iterator(input)){auto name=entry.path().filename().string();
        auto suffix=name.find(".initial.ramg");if(suffix==std::string::npos)continue;auto stem=name.substr(0,suffix);
        auto initial=read(entry.path()),expected=read(input/(stem+".ramg")),copies=read(input/(stem+".pre.cmd")),dl=read(input/(stem+".dl"));
        CHECK(initial.size()==0x300000&&expected.size()==initial.size()&&copies.size()%4==0&&dl.size()%4==0);
        sim_init(1);sim_write(0,initial.data(),unsigned(initial.size()));Io io;mslug::FtCommands commands;
        CHECK(commands.start({&io,Io::read,Io::write,Io::millis,Io::yield,Io::alive}));
        CHECK(commands.words(reinterpret_cast<const uint32_t*>(copies.data()),unsigned(copies.size()/4))&&commands.fence());
        std::vector<uint8_t> ram(initial.size());sim_read(0,ram.data(),unsigned(ram.size()));CHECK(ram==expected);
        // The row-major plane/sprite group uses one common BL616 scale. Its
        // exact C/F sampling origins stay in each logical instance's DL.
        CHECK(commands.begin()&&commands.load_identity()&&commands.scale(220752,223696)&&commands.set_matrix());
        const auto* words=reinterpret_cast<const uint32_t*>(dl.data());unsigned count=unsigned(dl.size()/4);CHECK(count&&words[count-1]==0);
        for(unsigned n=0;n<count-1;++n){uint32_t word=words[n];unsigned op=word>>24;
            if(op==0x15){CHECK(word==0x1500004c);continue;}if(op==0x16){CHECK(word==0x16000000);continue;}
            if(op==0x18){CHECK(word==0x18000000);continue;}if(op==0x19){CHECK(word==0x1900004b);continue;}
            CHECK(commands.words(&word,1));
        }
        CHECK(commands.swap(false));std::array<uint32_t,2048> actual{};sim_read(0x300000,reinterpret_cast<uint8_t*>(actual.data()),8192);
        unsigned n=0;while(n<2048&&actual[n])++n;CHECK(n<2048);++n;
        auto prefix=(output/stem).string();save(prefix+".ramg",ram.data(),unsigned(ram.size()));save(prefix+".dl",actual.data(),n*4);
        std::printf("%s: %u bytes of background copy commands, real BL616 RAM_G exact, shared hardware matrix, DL=%u\n",stem.c_str(),unsigned(copies.size()),n);
    }
}
