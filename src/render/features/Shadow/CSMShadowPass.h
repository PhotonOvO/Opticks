#pragma once

#include "CSMShadowCache.h"
#include "../../graph/Pass.h"
#include "../../graph/PassBindings.h"

#include <array>

namespace demo
{
	class CSMShadowPass final : public RenderPassNode
	{
	private:
		const VisibilityFrameData* m_visibility{};
		const FeatureSchedule* m_rtSchedule{};
	public:
		void setFrameInputs(const VisibilityFrameData* visibility, const FeatureSchedule* rtSchedule) noexcept
		{
			m_visibility = visibility;
			m_rtSchedule = rtSchedule;
		}

	public:
		using Bindings = CSMShadowPassView;

		class ShadowAtlasPass* computeSource{};
        CSMShadowPass() = default;
		explicit CSMShadowPass(Bindings bindings);
		void setCasters(ShadowCasterInputs inputs) noexcept { m_casters = inputs; }
		void setBindings(Bindings bindings) { m_bindings = bindings; }

		[[nodiscard]] const char* getName() const override { return "CSMShadow"; }
		[[nodiscard]] bool staticDependencies() const noexcept override { return true; }
		[[nodiscard]] HandleSlice<PassResourceDependency> getDependencies() const override;
		void execute(const PassContext& context) const override;

	private:
		ShadowCasterInputs m_casters{};
		Bindings m_bindings{};
		mutable CSMShadowCache m_cache{};
#ifdef MGIP_FRAME_TRACE
		mutable uint32_t m_sampleFrames{};
		mutable uint32_t m_renderedLayers{};
		mutable uint32_t m_requestedLayers{};
#endif
		mutable CSMShadowCacheIdentity m_commandWarmupIdentity{};
		mutable std::array<uint8_t, 64> m_commandWarmupPassCounts{};
	};
} // namespace demo
