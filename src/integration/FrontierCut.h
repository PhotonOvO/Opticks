#pragma once
#include "FrontierGeometry.h"
#include "../render/gpu_scene/FrontierTraversal.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace demo::host {

// Reference traversal. A group is a single atomic replacement, even if
// multiple parent pages refer to the same child range. The tolerance is in
// object space. A negative tolerance explicitly requests all leaf pages.
struct FrontierCut {
    using State=FrontierTraversal::State;
    static std::vector<FrontierTraversal::Node> nodes(const FrontierGeometry& archive) {
        std::vector<FrontierTraversal::Node> out;
        out.reserve(archive.pages().size());
        for(auto& p:archive.pages()) {
            out.push_back({p.group,p.groupEnd,p.child,p.childEnd,UINT32_MAX,p.level,p.error,p.mesh});
            if(p.group+1==out.size())
                for(auto id=p.child;id<p.childEnd;++id)out[id].parent=p.group;
        }
        return out;
    }
    struct Result {
        std::vector<uint32_t> selected,requests;
        float maxError{};
        uint32_t visits{},fallbacks{};
    };

    static Result select(const FrontierGeometry& archive,std::span<const State> state) {
        const auto pages=archive.pages();
        if(state.size()!=pages.size())throw std::invalid_argument("Incomplete cut state");
        Result out;
        auto visit=[&](auto&& self,uint32_t begin,uint32_t end)->void {
            for(uint32_t id=begin;id<end;) {
                const auto& p=pages[id];
                ++out.visits;
                bool refine=false;
                for(auto j=id;j<p.groupEnd;++j) {
                    if(!state[j].resident)throw std::invalid_argument("Missing pinned ancestor");
                    if(!std::isfinite(state[j].tolerance))throw std::invalid_argument("Nonfinite cut tolerance");
                    refine|=state[j].tolerance<p.error;
                }
                if(refine && !p.leaf()) {
                    const auto before=out.requests.size();
                    for(auto j=p.child;j<p.childEnd;++j)if(!state[j].resident)out.requests.push_back(j);
                    if(out.requests.size()==before) {
                        self(self,p.child,p.childEnd);
                        id=p.groupEnd;
                        continue;
                    }
                    ++out.fallbacks;
                }
                out.maxError=std::max(out.maxError,p.error);
                for(auto j=id;j<p.groupEnd;++j)out.selected.push_back(j);
                id=p.groupEnd;
            }
        };
        for(auto& m:archive.meshes())visit(visit,m.root,m.end);
        return out;
    }
};
} // namespace demo::host
