#pragma once
#include "../../graph/Pass.h"
#include <array>
#include <functional>
#include <vector>

namespace demo {
    struct HybridStagePass final : ComputePassNode {
        enum class Stage : unsigned { candidates, direct, diffuse, tiles, reflection, denoise, composite, count };
        void declare(Stage step, const std::array<TextureHandle,12>& images,
                     const std::array<BufferHandle,5>& buffers, bool native,bool denoise);
        const char* name{};
        std::vector<PassResourceDependency> inputs;
        std::function<void(const PassContext&)> record;
        const char* getName() const override { return name; }
        bool staticDependencies() const noexcept override { return true; }
        HandleSlice<PassResourceDependency> getDependencies() const override {
            return {inputs.data(), uint32_t(inputs.size())};
        }
        void execute(const PassContext& context) const override {
            record(context);
            context.produced();
        }
    };
}
