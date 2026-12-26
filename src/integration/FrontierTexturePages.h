#pragma once
#include "../scene/SceneAsset.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace demo::host {

// One texture binding per virtual image. Slot zero carries a linear page
// table in alpha. The coarse image and all fine pages have wrapped gutters.
inline uint32_t packBasePages(const SceneTexture& src, SceneTexture& dst, const uint8_t* input,
                              std::vector<uint8_t>& data, const float* linear, uint64_t& resident,
                              uint64_t& virtualCount) {
    constexpr uint32_t tile=64, pitch=tile+2;
    const uint32_t grid=src.width/tile;
    const uint32_t side=std::min(16u,dst.width/pitch);
    if(side<3 || src.width!=src.height || src.width%tile || grid>tile || src.isKtx2)return 0;
    const uint32_t extent=side*pitch, tail=side-1, coarse=tail*pitch-2;
    const uint32_t start=extent-tail*pitch;
    dst.width=dst.height=extent;
    dst.payloadSize=extent*extent*4;
    data.resize(dst.payloadOffset+dst.payloadSize);
    auto pixel=[&](uint32_t x,uint32_t y){return data.data()+dst.payloadOffset+4*(y*extent+x);};
    auto source=[&](uint32_t x,uint32_t y){return input+4*(y*src.width+x);};
    const bool srgb=src.format==SceneTextureFormat::rgba8Srgb;
    for(uint32_t y=0;y<coarse+2;++y)for(uint32_t x=0;x<coarse+2;++x){
        auto u=(x+coarse-1)%coarse,v=(y+coarse-1)%coarse;
        auto x0=u*src.width/coarse,x1=(u+1)*src.width/coarse;
        auto y0=v*src.height/coarse,y1=(v+1)*src.height/coarse;
        glm::vec4 sum(0);
        for(auto sy=y0;sy<y1;++sy)for(auto sx=x0;sx<x1;++sx){
            auto* p=source(sx,sy);
            for(int k=0;k<4;++k)sum[k]+=srgb && k<3?linear[p[k]]:p[k]/255.f;
        }
        sum/=float((x1-x0)*(y1-y0));
        for(int k=0;k<4;++k){
            float f=sum[k];
            if(srgb && k<3)f=f<=.0031308f?12.92f*f:1.055f*std::pow(f,1.f/2.4f)-.055f;
            pixel(start+x,start+y)[k]=uint8_t(std::clamp(f,0.f,1.f)*255+.5f);
        }
    }
    // Rank pages by contrast lost in the coarse level. Ties use virtual ID
    // for reproducible atlas layouts on the two backends.
    std::vector<std::pair<uint32_t,uint32_t>> requests;
    for(uint32_t page=0;page<grid*grid;++page){
        uint32_t error=0;
        for(uint32_t y=0;y<tile;y+=2)for(uint32_t x=0;x<tile;x+=2){
            auto sx=(page%grid)*tile+x,sy=(page/grid)*tile+y;
            auto* a=source(sx,sy);
            auto* b=pixel(start+1+sx*coarse/src.width,start+1+sy*coarse/src.height);
            for(int k=0;k<3;++k)error+=std::abs(int(a[k])-int(b[k]));
        }
        requests.emplace_back(error,page);
    }
    virtualCount+=requests.size();
    std::sort(requests.begin(),requests.end());
    for(uint32_t slot=1;slot<side*side && !requests.empty();++slot){
        auto x0=(slot%side)*pitch,y0=(slot/side)*pitch;
        if(x0>=start && y0>=start)continue;
        auto page=requests.back().second;
        requests.pop_back();
        ++resident;
        pixel(page%grid,page/grid)[3]=uint8_t(slot);
        for(uint32_t y=0;y<pitch;++y)for(uint32_t x=0;x<pitch;++x){
            auto sx=((page%grid)*tile+x+src.width-1)%src.width;
            auto sy=((page/grid)*tile+y+src.height-1)%src.height;
            std::memcpy(pixel(x0+x,y0+y),source(sx,sy),4);
        }
    }
    return 0x400000u | (grid<<8) | side;
}
}
