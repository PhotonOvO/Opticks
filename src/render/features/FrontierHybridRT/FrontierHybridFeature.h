#pragma once
#include "HybridStagePass.h"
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
    float resolutionLimit{1.f};
    float selectScale(float maximum) {
        if (!settings.enabled || settings.resolutionBudgetMs<=0 || settings.view!=0) {
            resolutionLimit=resolutionScale=maximum;
            return maximum;
        }
        if (resolutionLimit!=maximum) resolutionScale=resolutionLimit=maximum;
        return resolutionScale;
    }
    const char* denoiser{"none"};
    void schedule(PassExecutor&, IndirectLighting&);
    void deactivate();
    void shutdown() { state.reset(); retired.clear(); scalerPool.clear(); }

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
