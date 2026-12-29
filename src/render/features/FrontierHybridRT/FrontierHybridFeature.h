#pragma once
#include "HybridStagePass.h"
#include "FrontierBudget.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RendererSettings.h"
#include <array>
#include "../../../rhi/RHIDevice.h"
#include <functional>
#include <stdexcept>
#include <memory>
#include <vector>

namespace demo {
class IndirectLighting;

// Owned by the Frontier pipeline. Only the SDK's internal dispatches remain
// encapsulated in one graph node. The graph sees the inter-pass signals.
class FrontierHybridFeature final {
public:
    using Stage = HybridStagePass::Stage;
    static constexpr unsigned count = unsigned(Stage::count);
    static bool available() noexcept;
    FrontierHybridSettings settings{};
    uint32_t cameraCut{};
    // Published during GBuffer recording, valid through this frame's composite.
    const rhi::BufferHandle* compactSurfaceSlot{};
    // Changes apply at the next safe resize, never during graph recording.
    float resolutionScale{1.f};
    FrontierBudget budget;
    float selectScale(float maximum) {
        const auto& c=settings;
        const bool dynamic=c.enabled && c.view==0 && c.resolutionBudgetMs>0;
        budget.configure({c.frameBudgetMs,c.budgetMs,dynamic?c.resolutionBudgetMs:0.f,
            dynamic?std::max(.5f,maximum):maximum,c.samples,c.adaptive,c.worldCache,
            c.pathReuse>0 && c.reuseSpatial});
        return resolutionScale=budget.current().scale;
    }
    const char* denoiser{"none"};
    void schedule(PassExecutor&, IndirectLighting&);
    void deactivate();
    void shutdown();

private:
    struct State;
    struct CachedScaler {
        rhi::Extent2D input,output;
        std::unique_ptr<rhi::Device::TemporalDenoiser> value;
    };
    std::vector<CachedScaler> scalerPool;
    std::shared_ptr<State> state;
    std::vector<std::shared_ptr<State>> retired;
    std::array<HybridStagePass,count> nodes;
    void prepare(IndirectLighting&, const PassContext&);
};
}
