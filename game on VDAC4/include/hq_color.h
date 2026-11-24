// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace mslug {
// Fold the offline R-Type pen recipe into one straight-alpha hardware entry.
inline uint32_t hq_argb8888(const uint32_t* colors,uint16_t pair){
    const unsigned a=pair&255,b=pair>>8;
    uint32_t ca=a>>4?colors[a>>4]:0,cb=b>>4?colors[b>>4]:0;
    const unsigned aa=ca?(a&15)*17:0,ab=cb?(b&15)*17:0;
    if(!aa)return ab?(ab<<24)|(cb&0xffffff):0;
    if(!ab)return (aa<<24)|(ca&0xffffff);
    if(ab==255)return 0xff000000|(cb&0xffffff);
    const unsigned alpha=aa+ab-aa*ab/255;
    uint32_t out=alpha<<24;
    for(unsigned shift=0;shift<24;shift+=8){
        const unsigned black=(((ca>>shift)&255)*aa/255)*(255-ab)/255+((cb>>shift)&255)*ab/255;
        const unsigned channel=(black*255+alpha-1)/alpha;
        out|=(channel>255?255:channel)<<shift;
    }
    return out;
}
}
