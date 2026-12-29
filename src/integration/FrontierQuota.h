#pragma once

#include "FrontierMemory.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>

namespace demo::host {

// The live data budget counts unique page payloads. A page taking part
// in several raster/RT frames consumes one lease. Arena slack and driver
// alignment are measured separately by FrontierMemory.
class FrontierQuota {
public:
    struct Demand {
        uint64_t pinned{}, capacity{}, resident{}, logical{};
    };
    struct Usage {
        Demand geometry, texture, blas;
        uint64_t retired{}, pendingBuild{};
    };
    struct Limits {
        uint64_t geometry{}, texture{}, blas{};
    };
private:
    Limits limits;
    uint64_t budget{}, reserve{}, pinned{}, resident{}, peak{}, frames{}, deficient{}, over{};
    uint64_t core{}, mapped{}, transition{}, maxTransition{};
    bool below{};
    std::array<Demand,3> clients{};
    static uint64_t overhead(const FrontierMemory::Snapshot& sample) {
        using M=FrontierMemory;
        // History contains both cache generations. Signals and work
        // queues are independent allocations. Versioned tables and
        // scratch may overlap for a few frames while old users retire.
        uint64_t bytes=0;
        for(auto g:{M::history,M::queue,M::signals,M::traversal,M::uploads,M::feedback,
                    M::sceneTables,M::tlas,M::scratch})bytes+=sample.groups[g].physical;
        return bytes;
    }
public:
    Limits plan(uint64_t requested,const Usage& u,const FrontierMemory::Snapshot& memory) {
        budget=requested;
        reserve=std::max(reserve,overhead(memory));
        pinned=u.geometry.pinned+u.texture.pinned+u.blas.pinned;
        limits={};
        if(!budget)return limits;
        uint64_t remaining=budget>reserve+pinned ? budget-reserve-pinned : 0;
        std::array<Demand,3> demand{u.geometry,u.texture,u.blas};
        std::array<uint64_t*,3> dst{&limits.geometry,&limits.texture,&limits.blas};
        std::array<size_t,3> order{0,1,2};
        auto spare=[&](size_t j) {
            auto& d=demand[j];
            return std::max(d.capacity,d.pinned)-d.pinned;
        };
        // Max-min fairness. Small clients give unused quota back before
        // the next client takes its share. Never scale pinned data.
        std::sort(order.begin(),order.end(),[&](auto a,auto b){return spare(a)<spare(b);});
        for(size_t i=0;i<order.size();++i) {
            auto j=order[i];
            auto n=std::min(remaining/(order.size()-i),spare(j));
            *dst[j]=demand[j].pinned+n;
            remaining-=n;
        }
        return limits;
    }

    void record(const Usage& u,const FrontierMemory::Snapshot& m) {
        clients={u.geometry,u.texture,u.blas};
        pinned=0;
        mapped=0;
        for(auto& d:clients) {
            pinned+=d.pinned;
            mapped+=d.resident;
        }
        core=overhead(m);
        reserve=std::max(reserve,core);
        auto bottom=m.groups[FrontierMemory::blas].requested;
        transition=bottom>u.blas.resident?bottom-u.blas.resident:0;
        maxTransition=std::max(maxTransition,transition);
        resident=mapped+core;
        peak=std::max(peak,resident+transition);
        ++frames;
        const bool insufficient=budget && budget<pinned+core;
        if(insufficient && !below)
            std::fprintf(stderr,"[FrontierResidency] below_floor budget=%llu minimum=%llu retaining pinned proxies and tails\n",
                static_cast<unsigned long long>(budget),static_cast<unsigned long long>(pinned+core));
        below=insufficient;
        deficient+=insufficient;
        over+=budget && resident+transition>budget;
    }

    nlohmann::json report(const Usage& u) const {
        nlohmann::json result;
        constexpr const char* names[]={"geometry","texture","blas"};
        uint64_t caps[]={limits.geometry,limits.texture,limits.blas};
        for(size_t i=0;i<clients.size();++i) {
            auto& d=clients[i];
            result[names[i]]={{"pinned",d.pinned},{"capacity",d.capacity==UINT64_MAX?nlohmann::json(nullptr):nlohmann::json(d.capacity)},
                              {"resident",d.resident},
                              {"logical",d.logical},{"limit",caps[i]}};
        }
        auto floor=pinned+core;
        result.update({{"budget",budget},{"pinned",pinned},{"fixed",core},{"reserve",reserve},
            {"floor",floor},{"mapped",mapped},{"resident",resident},{"charged",resident+transition},{"peak",peak},
            {"retiring_pages",u.retired},{"building",u.pendingBuild},{"transition",transition},
            {"max_transition",maxTransition},{"frames",frames},{"over_frames",over},
            {"deficient_frames",deficient},{"deficit",budget && budget<floor?floor-budget:0},
            {"status",!budget?"unlimited":budget<floor?"below_floor":resident+transition>budget?"draining":
                      budget<reserve+pinned?"reserved":"within"}});
        return result;
    }
};
} // namespace demo::host
