#pragma once
#include "../../renderer/RendererCapabilities.h"
#include "../../frame/FrameSubmission.h"

namespace demo
{
	class SurfaceFactory final : public ISurfaceFactory
	{
		FrameSubmission& gpu;

	public:
		explicit SurfaceFactory(FrameSubmission& renderer) : gpu(renderer) {}

		std::unique_ptr<rhi::Surface> createSurface() const override
		{ return gpu.createSurface(); }
	};

#if !defined(__ANDROID__)
	class DisplayControl final : public IDisplayControl
	{
		SceneTargetAccess& targets;
		FrameSubmission& gpu;

	public:
		DisplayControl(FrameSubmission& renderer, SceneTargetAccess& targets) : gpu(renderer), targets(targets) {}

		void setVSync(bool enabled) override
		{ gpu.setVSync(enabled); }

		bool getVSync() const override
		{ return gpu.getVSync(); }

		void setFullscreen(bool enabled, void* platformHandle) override
		{ gpu.setFullscreen(enabled, platformHandle); }

		const char* getSwapchainPresentModeName() const override
		{ return gpu.getSwapchainPresentModeName(); }

		uint32_t getSwapchainImageCount() const override
		{ return targets.getSwapchainImageCount(); }

		rhi::Extent2D getDisplayExtent() const override
		{ return targets.getDisplayExtent(); }

		bool supportsTemporalUpscaling() const override
		{ return gpu.getRHIDevice().supportsTemporalUpscaling(); }
	};
#endif
}
