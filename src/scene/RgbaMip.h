#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>

namespace demo {
// The source mip defines exact area bins even for odd dimensions. RGB
// color is filtered in linear light. Alpha and data maps stay linear.
inline void filterRgbaMip(const uint8_t* in,uint32_t w,uint32_t h,uint8_t* out,
                          uint32_t nw,uint32_t nh,bool srgb) {
    static const auto decode = [] {
        std::array<float,256> table{};
        for(size_t i=0;i<table.size();++i) {
            float x=float(i)/255;
            table[i]=x<=.04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f);
        }
        return table;
    }();
    static const auto encode = [] {
        std::array<uint8_t,4097> table{};
        for(size_t i=0;i<table.size();++i) {
            float x=float(i)/4096;
            float v=x<=.0031308f ? 12.92f*x : 1.055f*std::pow(x,1.f/2.4f)-.055f;
            table[i]=uint8_t(255*v+.5f);
        }
        return table;
    }();
    for(uint32_t y=0;y<nh;y++) {
        const uint32_t y0=uint64_t(y)*h/nh,y1=uint64_t(y+1)*h/nh;
        for(uint32_t x=0;x<nw;x++) {
            const uint32_t x0=uint64_t(x)*w/nw,x1=uint64_t(x+1)*w/nw;
            float sum[4]{};
            for(uint32_t j=y0;j<y1;++j)for(uint32_t i=x0;i<x1;++i) {
                const auto* p=in+4*(size_t(j)*w+i);
                for(int c=0;c<3;++c)sum[c]+=srgb ? decode[p[c]] : float(p[c]);
                sum[3]+=p[3];
            }
            const float scale=1.f/float((x1-x0)*(y1-y0));
            for(int c=0;c<4;++c) {
                float v=sum[c]*scale;
                *out++=srgb && c<3 ? encode[size_t(v*4096+.5f)] : uint8_t(v+.5f);
            }
        }
    }
}
} // namespace demo
