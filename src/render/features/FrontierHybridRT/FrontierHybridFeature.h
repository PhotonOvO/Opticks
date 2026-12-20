#pragma once
#include "HybridStagePass.h"
#include "../../graph/PassExecutor.h"
#include "../../renderer/RendererSettings.h"
#include <array>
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
    void schedule(PassExecutor&, IndirectLighting&);
    void deactivate();
    void shutdown() { state.reset(); retired.clear(); }

private:
    struct State;
    std::shared_ptr<State> state;
    std::vector<std::shared_ptr<State>> retired;
    std::array<HybridStagePass,count> nodes;
    void prepare(IndirectLighting&, const PassContext&);
};
}
