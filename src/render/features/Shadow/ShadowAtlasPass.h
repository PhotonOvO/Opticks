#pragma once

#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

#include <cstdint>
#include <memory>
#include <vector>
#include <functional>
#include <utility>

namespace demo
{
	class ShadowAtlasPass final : public RenderPassNode
	{
	private:
		const FeatureSchedule* m_rtSchedule{};
	public:
		void setFrameInputs(const FeatureSchedule* rtSchedule) noexcept
		{
			m_rtSchedule = rtSchedule;
		}

	public:
		struct Bindings
		{
			ShadowAtlasPassView view{};
			std::function<void(uint32_t)> setAllocatedTiles{};
		};

		ShadowAtlasPass() = default;
		explicit ShadowAtlasPass(Bindings bindings);
		void setCasters(ShadowCasterInputs inputs) noexcept { m_casters = inputs; }
		void setBindings(Bindings bindings) { m_bindings = std::move(bindings); }
		rhi::Device* visibilityDevice{};
        rhi::ArgumentLayoutHandle materialLayout{};
        std::array<rhi::BufferHandle,2> shadowData{};
        mutable bool computeRecorded{};
        void setView(ShadowAtlasPassView view) { m_bindings.view = view; prepared=nullptr; }
        class FrontierVisibility* prepareAtlas(const PassContext&) const;
        mutable FrontierVisibility* prepared{};

		[[nodiscard]] const char* getName() const override { return "ShadowAtlas"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		ShadowCasterInputs m_casters{};
		Bindings m_bindings{};
        mutable std::vector<std::shared_ptr<class FrontierVisibility>> slots;
	};
} // namespace demo
