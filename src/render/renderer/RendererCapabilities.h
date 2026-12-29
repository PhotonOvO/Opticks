#pragma once

#include "../diagnostics/RendererDiagnostics.h"
#include "DDGIConfig.h"
#include "../features/Presentation/ScreenOverlay.h"
#include "../draw/VisibilityTypes.h"
#include "../diagnostics/RTHybridTelemetry.h"
#include "../raytracing/RTSubstituteCounters.h"
#include "../raytracing/RayScheduler.h"
#include "../pipelines/IntroSupport.h"
#include "../features/PathTracing/ReferencePathTracer.h"
#include "../../rhi/RHIDebugCounters.h"
#include "../../scene/RuntimeSceneUpdate.h"
#include "../gpu_scene/SceneUploadPlan.h"
#include <filesystem>
#include "../diagnostics/DebugResourceRegistry.h"
#include <limits>

namespace demo
{
	struct FrontierRayInput;
	class ISurfaceFactory
	{
	public:
		virtual ~ISurfaceFactory() = default;
		virtual std::unique_ptr<rhi::Surface> createSurface() const = 0;
	};

	class IRendererUi
	{
	public:
		virtual ~IRendererUi() = default;
		virtual void beginUiFrame() = 0;
		virtual void prepareUi(const RenderParams& params) = 0;
		virtual TextureHandle getViewportTextureHandle() const = 0;
		virtual uint64_t getViewportTextureID(TextureHandle handle) const = 0;
	};


	class ISceneUpload
	{
	public:
		virtual ~ISceneUpload() = default;
        virtual const SceneUploadResult* frontierBinding() const {return nullptr;}
        virtual bool frontierRays(FrontierRayInput&) {return false;}
        virtual rhi::Device* frontierDevice() {return nullptr;}
        virtual std::span<const shaderio::GPUCullObject> frontierObjects() const {return {};}
        virtual rhi::TextureHandle frontierTexture(uint32_t) const {return {};}
        virtual void bindTextureFeedback(rhi::BufferHandle) {}
        virtual void frontierMaterialChanged() {}
        virtual void bindFrontierPages(const FrontierPageDraws&) {}
		virtual void initializeGltfUploadResult(const GltfModel& model, GltfUploadResult& outResult) const = 0;
		virtual void uploadGltfModelBatch(
			const GltfModel& model,
			std::span<const uint32_t> textureIndices,
			std::span<const uint32_t> materialIndices,
			std::span<const uint32_t> meshIndices,
			GltfUploadResult& ioResult,
			rhi::CommandBuffer& cmd) = 0;
		virtual SceneUploadResult commitSceneUploadPlan(const SceneAsset&, const SceneUploadPlan&,
		                                              rhi::CommandBuffer&) = 0;
		virtual void waitForRuntimeSceneReaders() = 0;
		[[nodiscard]] virtual const char* updateRuntimeScene(SceneAsset& asset, const SceneUploadResult& binding,
		                                                   RuntimeSceneUpdate changes) = 0;
		virtual void executeUploadCommand(std::function<void(rhi::CommandBuffer&)> uploadFn) = 0;
		virtual void setSceneRenderingSuspended(bool suspended) = 0;
		virtual void destroyGltfResources(const GltfUploadResult& result) = 0;
		virtual MaterialHandle getMaterialHandle(uint32_t slot) const = 0;
		virtual void waitForIdle() = 0;
	};

#if !defined(__ANDROID__)
	class IDisplayControl
	{
	public:
		virtual ~IDisplayControl() = default;
		virtual void setVSync(bool enabled) = 0;
		virtual bool getVSync() const = 0;
		virtual void setFullscreen(bool enabled, void* platformHandle) = 0;
		virtual const char* getSwapchainPresentModeName() const = 0;
		virtual uint32_t getSwapchainImageCount() const = 0;
		virtual rhi::Extent2D getDisplayExtent() const = 0;
		virtual bool supportsTemporalUpscaling() const = 0;
	};

	class IGiDebug
	{
	public:
		virtual ~IGiDebug() = default;
		virtual DDGIConfig getDDGIConfig() const = 0;
		virtual void setDDGIConfig(const DDGIConfig& config) = 0;
		virtual void setDDGIEnabled(bool enabled) = 0;
		virtual bool loadDDGIMeshSDF(const std::filesystem::path& path, std::string& outError) = 0;
		virtual FlaxGIDebugSnapshot getFlaxGIDebugSnapshot() const = 0;
		virtual FlaxGIDebugViewSet getFlaxGIDebugViewSet() const = 0;
		virtual bool supportsRayQueryInCompute() = 0;
	};

	class IReferenceControl
	{
	public:
		virtual ~IReferenceControl() = default;
		virtual void setIntroSchedule(const IntroFrameSchedule& schedule) = 0;
		virtual IntroFrameSchedule getIntroSchedule() const = 0;
		virtual bool isIntroReferenceAvailable() const = 0;
		virtual ReferenceAccumulatorState getIntroReferenceState() const = 0;
		virtual void setIntroReferenceTargetSamples(uint32_t samples) = 0;
		virtual void setIntroReferenceMaxBounces(uint32_t bounces) = 0;
		virtual void setReferenceSampling(uint32_t seed, uint32_t blockSize, uint32_t output, bool restart = false) = 0;
		virtual void resetIntroReferenceAccumulation() = 0;
		virtual void setPTDebugQuadConfig(const PTDebugQuadConfig& config) = 0;
		virtual ScreenOverlay::TextureID getPTDebugQuadTextureId() const = 0;
		virtual uint32_t getActivePTDebugSignalMask() const = 0;
	};

	class IShadowDebug
	{
	public:
		virtual ~IShadowDebug() = default;
		virtual const shaderio::ShadowUniforms* getShadowUniformsData() const = 0;
		virtual uint32_t getCascadeResolution() const = 0;
	};

	class ITelemetry
	{
	public:
		virtual ~ITelemetry() = default;
		virtual const shaderio::GPUCullStats& getLastGPUCullingStats() const = 0;
		virtual bool isGPUCullingStatsValid() const = 0;
		// Nonblocking. Headless captures can target their own completed
		// submission instead of inheriting a previous overlay observation.
		virtual bool readCullingStats(rhi::SubmissionToken, shaderio::GPUCullStats&) const { return false; }
		virtual RuntimeProfileSnapshot getRuntimeProfileSnapshot() const = 0;
		virtual rhi::RHIHotPathCounters getRhiHotPathCounters() const noexcept = 0;
		virtual HybridTelemetrySnapshot getHybridTelemetrySnapshot() const noexcept = 0;
		virtual const RTSubstituteCounters& getSubstituteCounters() const noexcept = 0;
		virtual void resetSubstituteCounters() noexcept = 0;
		virtual void resetRhiHotPathCounters() noexcept = 0;
		virtual uint32_t frameSlotCount() const = 0;
		virtual VisibilityDiagnostics visibilityDiagnostics() const = 0;
		virtual RendererRuntimeStats getRendererRuntimeStats() const = 0;
		virtual bool isExperimentalMeshletPathEnabled() const = 0;
		virtual RayScheduler::ReflectionTileStats getReflectionTileStats() const = 0;
	};

	class ISceneValidation
	{
	public:
		virtual ~ISceneValidation() = default;
		virtual void validateSceneRegistry() = 0;
	};
#endif

} // namespace demo

namespace demo
{
	// Pointers borrow renderer-owned services until destruction, including before init.
	struct RendererServices
	{
		ISurfaceFactory* surfaceFactory{};
		IRendererUi* rendererUi{};
		ISceneUpload* sceneUpload{};
#if !defined(__ANDROID__)
		IDisplayControl* displayControl{};
		IGiDebug* giDebug{};
		IReferenceControl* referenceControl{};
		IShadowDebug* shadowDebug{};
		DebugResourceRegistry* debugResources{};
		ITelemetry* telemetry{};
		ISceneValidation* sceneValidation{};
#endif
	};
}
