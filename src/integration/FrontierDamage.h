#pragma once

#include <glm/glm.hpp>
#include <array>
#include <algorithm>

namespace demo::host {

// Camera history is in unjittered screen coordinates. Bound each replaced
// cluster in both views and dilate by the reconstruction footprint. Clip the
// box edges to positive w before dividing to cover near-plane crossings.
class FrontierDamage {
    glm::uvec3 words{};
public:
    glm::uvec3 mask() const {return words;}
    void box(const glm::mat4& m,glm::vec3 low,glm::vec3 high,glm::uvec2 extent) {
        constexpr float plane=1.e-5f;
        glm::vec2 a(1.e30f),b(-1.e30f);
        auto include=[&](glm::vec4 p) {
            auto ndc=glm::vec2(p)/std::max(plane,p.w);
            a=glm::min(a,ndc);
            b=glm::max(b,ndc);
        };
        std::array<glm::vec4,8> corners;
        for(int i=0;i<8;++i) {
            auto p=m*glm::vec4(i&1?high.x:low.x,i&2?high.y:low.y,i&4?high.z:low.z,1.f);
            corners[i]=p;
            if(p.w>=plane)include(p);
            for(int j=1;j<=4;j*=2)if(i&j) {
                auto q=corners[i^j];
                if((p.w>=plane)!=(q.w>=plane)) {
                    auto r=p+(q-p)*((plane-p.w)/(q.w-p.w));
                    include(glm::vec4(glm::vec3(r),plane));
                }
            }
        }
        auto footprint=4.f/glm::vec2(extent);
        a=glm::max(a-footprint,glm::vec2(-1.f));
        b=glm::min(b+footprint,glm::vec2(1.f));
        if(a.x>b.x || a.y>b.y)return;
        auto tile=[](glm::vec2 p) {
            return glm::min(glm::ivec2((p+1.f)*glm::vec2(6,3)),glm::ivec2(11,5));
        };
        auto lo=tile(a),hi=tile(b);
        for(int y=lo.y;y<=hi.y;++y)for(int x=lo.x;x<=hi.x;++x) {
            int id=y*12+x;
            words[id/24]|=1u<<(id%24);
        }
    }
};
} // namespace demo::host
