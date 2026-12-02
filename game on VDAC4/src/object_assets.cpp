// SPDX-License-Identifier: MIT
#include "object_assets.h"
#include "object_key.h"
#include <cstring>
namespace mslug {
namespace {
uint32_t crc_step(const void* data,unsigned n,uint32_t c){auto* p=static_cast<const uint8_t*>(data);while(n--){c^=*p++;for(unsigned k=0;k<8;++k)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return c;}
int cmp(const uint32_t* a,const uint32_t* b){for(unsigned n=0;n<4;++n)if(a[n]!=b[n])return a[n]<b[n]?-1:1;return 0;}
}
void ObjectAssets::close(){if(io_.deallocate){for(auto*& p:sources_)if(p){io_.deallocate(io_.context,p);p=nullptr;}for(auto*& p:parts_)if(p){io_.deallocate(io_.context,p);p=nullptr;}if(tiles_){io_.deallocate(io_.context,tiles_);tiles_=nullptr;}}count_=part_count_=0;clear_lookup();}
void ObjectAssets::clear_lookup(){
    ++generation_;
    for(auto& set:lookup_)set.count=set.next=0;
    lookup_hits_=lookup_searches_=0;
}
ObjectAssets::~ObjectAssets(){close();}
bool ObjectAssets::start(AssetReader reader,VideoIo io,uint32_t base,unsigned bytes){
    if(sources_[0]||!io.allocate||!io.deallocate||!reader.read_at||bytes<4096)return fail("OBJECT ASSETS STATE");
    clear_lookup();
    uint32_t h[32];if(!reader.read_at(reader.context,base,reinterpret_cast<uint8_t*>(h),sizeof h))return fail("OBJECT HEADER READ");
    const bool tiles32=!std::memcmp(h,"MSOBJDM5",8)&&h[2]==5;
    bool universal=tiles32||(!std::memcmp(h,"MSOBJDM4",8)&&h[2]==4);
    bool banked=universal||(!std::memcmp(h,"MSOBJDM3",8)&&h[2]==3);
    if((!banked&&(std::memcmp(h,"MSOBJDM2",8)||h[2]!=2))||h[3]!=4096||!h[4]||h[4]>65535||h[5]>65535||h[9]!=bytes||h[6]!=4096||base>0xffffffffu-bytes||
       h[7]%4096||h[8]%4096||h[6]>bytes||h[4]*24>bytes-h[6]||h[7]<h[6]+h[4]*24||h[7]>bytes||h[5]*16>bytes-h[7]||
       h[8]<h[7]+h[5]*16||h[8]>bytes||h[15]!=64||h[16]!=1||h[17]!=1||h[18]!=128||h[19]!=1024||h[21]!=2||h[14]>h[5]||h[12]!=h[14]||h[13]!=h[12]+64||h[5]!=h[13]+64)
        return fail("OBJECT HEADER FORMAT");
    if(banked&&(h[22]!=15||h[23]!=32768||(h[8]&32767)||((bytes-h[8])&32767)))return fail("OBJECT BANK FORMAT");
    if(!reader.read_at(reader.context,base+128,font_empty_,1024))return fail("OBJECT FONT MASK READ");
    if(~crc_step(font_empty_,1024,~0u)!=h[20])return fail("OBJECT FONT MASK CRC");
    if(h[26]!=8||h[27]!=8||h[28]!=16||h[24]<h[8]||h[25]<h[8]||(h[24]&4095)||(h[25]&4095)||h[24]>bytes||h[25]>bytes||
       4194304u>bytes-h[24]||4194304u>bytes-h[25])return fail("OBJECT FONT VARIANTS FORMAT");
    io_=io;
    uint32_t crc=~0u;const char* problem=nullptr;
    for(unsigned first=0;!problem&&first<h[4];first+=chunk){unsigned n=h[4]-first;if(n>chunk)n=chunk;
        auto*& p=sources_[first/chunk];p=static_cast<Source*>(io.allocate(io.context,n*sizeof(Source)));
        if(!p){problem="OBJECT INDEX MEMORY";break;}
        if(!reader.read_at(reader.context,base+h[6]+first*24,reinterpret_cast<uint8_t*>(p),n*24)){problem="OBJECT INDEX READ";break;}
        crc=crc_step(p,n*24,crc);
        for(unsigned k=0;k<n;++k){const auto& s=p[k];
            if((first+k&&cmp(source(first+k-1).key,s.key)>=0)||s.first>h[14]||s.count>h[14]-s.first||!s.width||!s.height||s.width>4095||s.height>2047){problem="OBJECT INDEX FORMAT";break;}}
    }
    if(!problem&&~crc!=h[10])problem="OBJECT INDEX CRC";
    crc=~0u;
    for(unsigned first=0;!problem&&first<h[5];first+=chunk){unsigned n=h[5]-first;if(n>chunk)n=chunk;
        auto*& p=parts_[first/chunk];p=static_cast<Part*>(io.allocate(io.context,n*sizeof(Part)));
        if(!p){problem="OBJECT PART MEMORY";break;}
        if(!reader.read_at(reader.context,base+h[7]+first*16,reinterpret_cast<uint8_t*>(p),n*16)){problem="OBJECT PART READ";break;}
        crc=crc_step(p,n*16,crc);
        for(unsigned k=0;k<n;++k){const auto& a=p[k];uint32_t pixels=a.width()*a.height();
            if((a.bounds>>30)||(a.opaque>>31)||!a.bytes||a.bytes>65024||(a.bytes&511)||(a.offset&(banked?511:4095))||
               a.offset<h[8]||a.offset>bytes||a.bytes>bytes-a.offset||pixels>a.bytes||!a.phases||
               (banked&&a.bytes>32768-(a.offset&32767))||
               (a.solid()&&(a.solid_x()+a.solid_width()>a.width()||a.solid_y()+a.solid_height()>a.height()))){problem="OBJECT PART FORMAT";break;}}
    }
    if(!problem&&~crc!=h[11])problem="OBJECT PART CRC";
    if(!problem&&universal){
        if(h[30]!=32768||(h[29]&32767)||h[29]<h[8]||h[29]>bytes||h[30]>bytes-h[29])problem="OBJECT TILES FORMAT";
        else{
            tiles_=static_cast<uint8_t*>(io.allocate(io.context,32768));
            if(!tiles_)problem="OBJECT TILES MEMORY";
            else if(!reader.read_at(reader.context,base+h[29],tiles_,32768))problem="OBJECT TILES READ";
            else if(~crc_step(tiles_,32768,~0u)!=h[31])problem="OBJECT TILES CRC";
            else for(unsigned n=0,rows=tiles32?4096:1024,unit=tiles32?8192:32768;n<rows;++n){uint32_t at;std::memcpy(&at,tiles_+n*4,4);
                if(at!=0xffffffffu&&((at&(unit-1))||at<h[8]||at>bytes||unit>bytes-at)){problem="OBJECT TILE BANK FORMAT";break;}}
        }
    }
    if(problem){close();return fail(problem);}
    if(banked&&((h[24]|h[25])&32767)){close();return fail("OBJECT FONT BANK ALIGNMENT");}
    build_key_ranges(key_ranges_,h[4],[this](unsigned i){return source(i).key[0];});
    count_=h[4];part_count_=h[5];font_[0]=h[12];font_[1]=h[13];font_variants_[0]=h[24];font_variants_[1]=h[25];base_=base;data_at_=h[8];length_=bytes;bank_shift_=banked?15:0;tile_shift_=tiles32?5:7;error_="";return true;
}
const ObjectAssets::Source* ObjectAssets::find(const uint32_t* key)const{
    auto& set=lookup_[(key[0]^(key[1]>>7)^(key[2]>>15)^(key[3]>>24))&31];
    for(unsigned i=0;i<set.count;++i){
        const auto& cached=set.entries[(set.next+3u-i)&3u];
        if(!cmp(cached.key,key)){++lookup_hits_;return cached.value;}
    }
    ++lookup_searches_;
    const unsigned prefix=key[0]>>24,end=count_?key_ranges_[prefix+1]:0;
    unsigned lo=count_?key_ranges_[prefix]:0,hi=end;
    while(lo<hi){unsigned m=(lo+hi)/2;if(cmp(source(m).key,key)<0)lo=m+1;else hi=m;}
    auto& cached=set.entries[set.next];
    set.next=(set.next+1u)&3u;
    if(set.count<4)++set.count;
    cached.value=lo<end&&!cmp(source(lo).key,key)?&source(lo):nullptr;
    std::memcpy(cached.key,key,sizeof cached.key);return cached.value;
}
bool ObjectAssets::range(uint32_t at,unsigned bytes,Range& out)const{
    if(at<data_at_||at>length_||bytes>length_-at||!bytes)return false;
    if(!bank_shift_){out={base_+at,bytes,0};return true;}
    const unsigned bank=split_?split_->bank_bytes(base_+at):32768;
    unsigned offset=at&(bank-1);if(bytes>bank-offset)return false;
    out={base_+(at&~(bank-1)),bank,offset};return true;
}
bool ObjectAssets::tile(unsigned code,Range& out,bool& nonempty)const{
    if(!tiles_||code>=131072)return false;
    nonempty=(tiles_[16384+code/8]>>(code&7))&1;if(!nonempty){out={};return true;}
    uint32_t at;std::memcpy(&at,tiles_+(code>>tile_shift_)*4,4);if(at==0xffffffffu)return false;
    return range(at+(code&((1u<<tile_shift_)-1))*256,256,out);
}
}
