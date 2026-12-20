#pragma once

#include "../../rhi/RHIDevice.h"
#include "../renderer/FeatureSelection.h"
#include <functional>

namespace demo
{
	struct ScreenSpaceTargets
	{
		ScreenFeatures selected{};
		rhi::TextureHandle aoRawImage{};
		rhi::TextureViewHandle aoRawView{};
		rhi::TextureHandle aoDenoisedImage{};
		rhi::TextureViewHandle aoDenoisedView{};
		rhi::TextureHandle ssrRawImage{};
		rhi::TextureViewHandle ssrRawView{};
		rhi::TextureHandle ssrDenoisedImage{};
		rhi::TextureViewHandle ssrDenoisedView{};
		rhi::Extent2D indirectLightingLifecycleHalfExtent{};

		[[nodiscard]] bool ready() const noexcept
		{
			return (!selected.gtao || (!aoRawImage.isNull() && !aoDenoisedImage.isNull())) &&
			       (!selected.ssr || (!ssrRawImage.isNull() && !ssrDenoisedImage.isNull()));
		}
		void allocate(auto&& create)
		{
			if (selected.gtao)
			{
				create(rhi::TextureFormat::r16Sfloat, aoRawImage, aoRawView, true);
				create(rhi::TextureFormat::r16Sfloat, aoDenoisedImage, aoDenoisedView, true);
			}
			if (selected.ssr)
			{
				create(rhi::TextureFormat::rgba16Sfloat, ssrRawImage, ssrRawView, false);
				create(rhi::TextureFormat::rgba16Sfloat, ssrDenoisedImage, ssrDenoisedView, false);
			}
		}
		void release(auto&& destroy)
		{
			destroy(aoRawImage, aoRawView);
			destroy(aoDenoisedImage, aoDenoisedView);
			destroy(ssrRawImage, ssrRawView);
			destroy(ssrDenoisedImage, ssrDenoisedView);
		}
	};

	struct ShadowTargets
	{
		rhi::TextureHandle shadowAtlasImage{};
		rhi::TextureViewHandle shadowAtlasView{};
		rhi::Extent2D shadowAtlasExtent{2048u, 2048u};
	};

	struct HybridRTTargets
	{
		rhi::TextureHandle rtgiDiffuseRaw{};
		rhi::TextureViewHandle rtgiDiffuseRawView{};
		rhi::TextureHandle rtReflectionRaw{};
		rhi::TextureViewHandle rtReflectionRawView{};
		float rtgiAppliedResolutionScale{0.0f};
		rhi::Extent2D rtgiTraceExtent{};
	};

	struct ReconstructionTargets
	{
		rhi::TextureHandle rtgiDiffuseHistory[2]{};
		rhi::TextureViewHandle rtgiDiffuseHistoryView[2]{};
		rhi::TextureHandle rtReflectionHistory[2]{};
		rhi::TextureViewHandle rtReflectionHistoryView[2]{};
		rhi::TextureHandle rtgiDiffuseResolved{};
		rhi::TextureViewHandle rtgiDiffuseResolvedView{};
		rhi::TextureHandle rtReflectionResolved{};
		rhi::TextureViewHandle rtReflectionResolvedView{};
	};

	// Coordinates resize of module-owned targets sharing the same scene extent.
	struct PersistentRenderTargets
	{
		PersistentRenderTargets(ScreenSpaceTargets& screenSpaceTargets,
		                        ShadowTargets& shadowTargets,
		                        HybridRTTargets& hybridRTTargets,
		                        ReconstructionTargets& reconstructionTargets) noexcept
			: screenSpace(screenSpaceTargets),
			  shadow(shadowTargets),
			  hybridRT(hybridRTTargets),
			  reconstruction(reconstructionTargets) {}
		PersistentRenderTargets(const PersistentRenderTargets&) = delete;
		PersistentRenderTargets& operator=(const PersistentRenderTargets&) = delete;

		using Upload = std::function<void(std::function<void(rhi::CommandBuffer&)>)>;
		enum class Change { none, traceOnly, full };
		Change resize(rhi::Device&, rhi::Extent2D sceneExtent, float rtgiScale, const Upload&, bool hybrid);
		void shutdown(rhi::Device&);

	private:
		ScreenSpaceTargets& screenSpace;
		ShadowTargets& shadow;
		HybridRTTargets& hybridRT;
		ReconstructionTargets& reconstruction;

		rhi::Extent2D m_sceneExtent{};
	};
}
