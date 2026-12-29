#include "FrontierMemory.h"
#include <algorithm>
#include <stdexcept>

namespace demo::host {
FrontierMemory::FrontierMemory(rhi::Device& d):device(d) {
    previous=device.observeAllocations(this);
    if(previous) {
        device.observeAllocations(previous);
        throw std::logic_error("Allocation observer already installed");
    }
    sample();
}
FrontierMemory::~FrontierMemory() {
    device.observeAllocations(previous);
}

FrontierMemory::Group FrontierMemory::classify(Kind kind, std::string_view name) {
    // Resource names identify pools, never ownership. The native pointer
    // identifies the backing even if two otherwise identical names coexist.
    if(kind==Kind::bottom)return blas;
    if(kind==Kind::top)return tlas;
    if(name=="Frontier.PagePool")return geometry;
    if(name=="SceneAssetTexture" || name=="GltfTexture")return texture;
    if(name=="Frontier.History" || name=="Frontier.PreviousInstances" ||
       name=="Frontier.MetalFilterHistory" || name=="Frontier.REBLUR")return history;
    if(name.starts_with("Frontier.Queue"))return queue;
    if(name=="Frontier.HybridRT" || name=="Frontier.SpecularHitDistance")return signals;
    if(name.starts_with("Frontier.BLAS.") || name=="ASManager.Scratch" ||
       name=="ASManager.CompactedSizes")return scratch;
    if(name=="ASManager.Instances" || name.starts_with("GPUGeometryMaterialDB.") ||
       name=="Frontier.FramePages" || name=="Frontier.FrameClusters")return sceneTables;
    if(name=="Frontier.PageStaging" || name=="Frontier.Pose" || name=="Frontier.VT.Patches")return uploads;
    if(name.starts_with("Frontier.VT."))return feedback;
    if(name=="Frontier.DAG" || name=="Frontier.Cut" || name=="Frontier.Feedback" ||
       name=="Frontier.Residency")return traversal;
    return other;
}

void FrontierMemory::allocated(const void* key,Kind kind,const char* label,
                               uint64_t requested,uint64_t physical) noexcept {
    std::scoped_lock guard(mutex);
    auto group=classify(kind,label?label:"");
    // Zero is the "not available" sentinel. Do not quietly call the
    // resource's requested size its device allocation.
    if(!key || !physical || physical==UINT64_MAX) {
        ++state.failures;
        return;
    }
    try {
        if(!records.emplace(key,Record{group,requested,physical}).second) {
            ++state.failures;
            return;
        }
    } catch(...) {
        ++state.failures;
        return;
    }
    ++state.allocations;
    for(auto* c:{&state.groups[group],&state.total}) {
        ++c->count;
        c->requested+=requested;
        c->physical+=physical;
        c->peak=std::max(c->peak,c->physical);
    }
}
void FrontierMemory::retiring(const void* key) noexcept {
    std::scoped_lock guard(mutex);
    auto it=records.find(key);
    if(it==records.end() || it->second.retiring)return;
    auto& a=it->second;
    a.retiring=true;
    state.groups[a.group].retiring+=a.physical;
    state.total.retiring+=a.physical;
}
void FrontierMemory::released(const void* key) noexcept {
    std::scoped_lock guard(mutex);
    auto it=records.find(key);
    if(it==records.end())return; // e.g. startup resources predating this observer
    auto& a=it->second;
    for(auto* c:{&state.groups[a.group],&state.total}) {
        --c->count;
        c->requested-=a.requested;
        c->physical-=a.physical;
        if(a.retiring)c->retiring-=a.physical;
    }
    records.erase(it);
    ++state.releases;
}
FrontierMemory::Snapshot FrontierMemory::sample() {
    auto bytes=device.currentAllocatedBytes();
    std::scoped_lock guard(mutex);
    state.device=bytes;
    state.devicePeak=std::max(state.devicePeak,bytes);
    return state;
}
nlohmann::json FrontierMemory::report(const Snapshot& s) {
    static constexpr const char* names[]={"geometry","texture","blas","tlas","scratch","scene_tables",
        "history","queue","signals","traversal","uploads","feedback","other"};
    static_assert(std::size(names)==groupCount);
    auto cost=[](const Cost& c) {
        return nlohmann::json{{"physical",c.physical},{"requested",c.requested},{"peak",c.peak},
                              {"retiring",c.retiring},{"count",c.count}};
    };
    nlohmann::json out{{"tracked",cost(s.total)},{"device",s.device},{"device_peak",s.devicePeak},
        {"failures",s.failures},{"allocations",s.allocations},{"releases",s.releases}};
    for(size_t i=0;i<groupCount;++i)out["groups"][names[i]]=cost(s.groups[i]);
    return out;
}
} // namespace demo::host
