#pragma once

#include "../../graph/LocalPhase.h"
#include <vector>
#include "../../graph/PassExecutor.h"

namespace demo {
// Only dependencies entering/leaving the render scope are visible to the graph.
// The three GBuffer attachments die at the lighting phase. Depth survives for transparency.
class TileDeferredPass final : public RenderPassNode {
    const LocalSurfacePhase* geometry{};
    const LocalReadPhase* lighting{};
    std::vector<PassResourceDependency> edges;
public:
    void bind(const LocalSurfacePhase& g,const LocalReadPhase& l) {
        geometry=&g; lighting=&l;
        edges.clear();
        auto surface=g.getDependencies();
        for(unsigned i=0;i<surface.count;++i) {
            auto dep=surface.data[i];
            if(dep.type==PassResourceType::texture) {
                if(dep.textureHandle==kPassGBuffer0Handle || dep.textureHandle==kPassGBuffer1Handle ||
                   dep.textureHandle==kPassGBuffer2Handle)
                    dep.discardAfter=true;
            }
            edges.push_back(dep);
        }
#ifdef MGIP_TILE_DEFERRED
        edges.push_back(PassResourceDependency::texture(kPassVelocityHandle, ResourceAccess::write,
            rhi::StageFlags::rasterColorOut, rhi::HazardFlags::textureWrites,
            rhi::ResourceState::ColorAttachment).required());
#endif
        auto light=l.getDependencies();
        for(unsigned i=0;i<light.count;++i) {
            auto dep=light.data[i];
            if(dep.type==PassResourceType::texture && (dep.textureHandle==kPassSceneDepthHandle || dep.textureHandle==kPassAODenoisedHandle ||
               dep.textureHandle==kPassGBuffer0Handle || dep.textureHandle==kPassGBuffer1Handle ||
               dep.textureHandle==kPassGBuffer2Handle)) continue;
            edges.push_back(dep);
        }
    }
    const char* getName() const override {return "TileDeferred";}
    bool recordsTileStatistics() const noexcept override { return true; }
    bool staticDependencies() const noexcept override {return true;}
    HandleSlice<PassResourceDependency> getDependencies() const override {
        return {edges.data(),uint32_t(edges.size())};
    }
    bool shouldRecord(const PassContext& c) const override {
        return geometry->shouldRecord(c) && lighting->shouldRecord(c);
    }
    void execute(const PassContext& c) const override {geometry->recordSurface(c,lighting);}
};

}
