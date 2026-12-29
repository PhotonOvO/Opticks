#pragma once
#include "../graph/FrameExecutor.h"

#include "../renderer/RendererGraph.h"
#include "../pipelines/TemporalBindings.h"
#include "../diagnostics/RendererDiagnostics.h"
#include "../features/HybridRT/FurnaceResources.h"
#include "../gpu_scene/SceneUploadState.h"
#include "../gpu_scene/SceneDrawIndex.h"
#include "../features/Geometry/GeometryFeature.h"
#include "../features/Surface/SurfaceFeature.h"
#include "../features/Shadow/ShadowFeature.h"
#include "../features/Lighting/LightingFeature.h"
#include "../features/ScreenSpace/ScreenSpaceFeature.h"
#include "../features/RTScene/RTSceneFeature.h"
#include "../features/HybridRT/HybridRTFeature.h"
#include "../features/RadianceCache/RadianceCacheFeature.h"
#include "../features/Reconstruction/ReconstructionFeature.h"
#include "../features/PostProcess/PostProcessFeature.h"
#include "../features/DebugDraw/DebugDrawFeature.h"
#include "../gpu_scene/GPUSceneRegistry.h"
#include "../features/Lighting/LightResources.h"
#include "../gpu_scene/GPUMeshletBuffer.h"
#include "../resources/HiZDepthPyramid.h"
#include "../features/Lighting/IBLResources.h"
#include "../../scene/geometry/MeshletConverter.h"
#include "../gpu_scene/AccelerationStructureManager.h"
#include "../pipelines/IntroHybridPipeline.h"
#include "../raytracing/ReferenceConstants.h"
#include "../pipelines/ReferenceResources.h"
#include "../raytracing/SHaRCRenderer.h"
#include "../diagnostics/RTHybridTelemetry.h"
#include "../raytracing/RTSubstituteCounters.h"
#include "../pipelines/RTPipeline.h"
#include "../raytracing/RadianceCache.h"
#include "../raytracing/RayScheduler.h"
#include "../raytracing/SignalReconstruction.h"
#include "../features/HybridRT/StochasticDirectLightFeature.h"
#include "../gpu_scene/GPUGeometryMaterialDB.h"
#include "FrameHistory.h"
#include "../features/Presentation/PresentationFeature.h"
#include "../../scene/RuntimeSceneUpdate.h"
#include "../resources/FlaxDDGIResources.h"
#include "../renderer/FlaxGIDebugModel.h"
#include "../features/Geometry/VisibilitySortFeature.h"
#include "../pipelines/SceneResourceBindings.h"
#include "../graph/PassBindings.h"
#include "../renderer/DDGIConfig.h"
#include "../draw/DrawStream.h"
#include "../graph/PassExecutor.h"
#include "../diagnostics/PassProfiler.h"
#include "../resources/PipelineResources.h"
#include "../pipelines/RasterPipelineLifecycle.h"
#include "../pipelines/LightingPipelineLifecycle.h"
#include "../resources/ArgumentTableOwner.h"
#include "../features/Presentation/ImGuiOverlayHost.h"
#include "../features/Shadow/CSMShadowResources.h"
#include "../gpu_scene/SceneResources.h"
#include "../resources/PersistentRenderTargets.h"
#include "../pipelines/IndirectLightingLifecycle.h"
#include "../gpu_scene/MeshPool.h"
#include "../features/Lighting/LightingResources.h"
#include "../draw/VisibilityFrame.h"
#include "../draw/VisibilityResources.h"
#include "FrameSubmission.h"

#include "../../core/AtomicSharedPtr.h"
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace demo
{
	enum class SceneDrawBucket : uint32_t;

	struct FrameTypes
	{

		// Opaque snapshot of the per-frame bitonic visibility-sort resources, so the
		// visibility-sort pass can record without reaching into renderer internals.
		using VisibilitySortKeygenPushConstants = demo::VisibilitySortKeygenPushConstants;
		using VisibilitySortDispatch = demo::VisibilitySortDispatch;


		using ScreenPassTargets = demo::ScreenPassTargets;
		struct FramePublication
		{
			uint32_t preparedFrameIndex = ~0u;
			RecordedHistoryImages images{};
			bool preparedClusterStatsProducer = false;

			};
		struct DirtyRange
		{
			uint32_t first{0};
			uint32_t count{0};
		};

		struct PersistentDrawFrameUploadState
		{
			std::vector<DirtyRange> dirtyRanges;
			bool fullUploadPending{true};
		};
	};

	class SceneUpdates;
	class PipelineLifecycle;
	class LightingSetup;
	class IndirectLighting;
	class OverlayInteraction;
	class VisibilitySetup;
	class FramePreparation;

	struct FrameState final
	{
		FrameState(ScreenSpaceFeature& screen, ShadowFeature& shadow, FramePolicy& policy, ReconstructionFeature& reconstruction)
			: m_targets{screen.targets, shadow.targets,
			            policy.targets, reconstruction.targets} {}

		PersistentRenderTargets m_targets;
		RenderFrameTargets m_frameTargets{};
		RendererRuntimeStats m_runtimeStats{};
		RenderSceneView m_sceneView{};
		bool m_useHybridGraph{false};
		PresentationFeature presentation;
		rhi::SamplerHandle m_linearClampSamplerHandle{};
        rhi::BufferHandle m_textureFeedback{};
        bool m_virtualTextures{};
		rhi::SamplerHandle m_linearRepeatSamplerHandle{};
	};

	class SceneUpdates : public FrameTypes
	{
	public:
		GeometryFeature& m_geometryFeature;
		SurfaceFeature& m_surfaceFeature;
		ShadowFeature& m_shadowFeature;
		LightingFeature& m_lightingFeature;
		RayResources* const& m_rays;
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;
		VisibilitySortFeature& m_sort;
		FrameSubmission& m_submission;
		RasterDeviceState& m_deviceState;
		SceneTargetAccess& m_sceneTargets;
		CullingStreams& m_streams;
		SceneTransfers& m_assets;
		TemporalBindings& m_temporal;
		GPUScene& m_scene;
		FrameState& m_data;
		VisibilitySetup& m_peerVisibility;

		SceneUpdates(GeometryFeature& geometryFeature,
			SurfaceFeature& surfaceFeature,
			ShadowFeature& shadowFeature,
			LightingFeature& lightingFeature,
			RayResources* const& rays,
			ReconstructionFeature& reconstructionFeature,
			PostProcessFeature& postProcessFeature,
			VisibilitySortFeature& sort,
			FrameSubmission& submission,
			RasterDeviceState& deviceState,
			SceneTargetAccess& sceneTargets,
			CullingStreams& streams,
			SceneTransfers& assets,
			TemporalBindings& temporal,
			GPUScene& scene,
			FrameState& data,
			VisibilitySetup& peerVisibility) noexcept
			: m_geometryFeature(geometryFeature),
			  m_surfaceFeature(surfaceFeature),
			  m_shadowFeature(shadowFeature),
			  m_lightingFeature(lightingFeature),
			  m_rays(rays),
			  m_reconstructionFeature(reconstructionFeature),
			  m_postProcessFeature(postProcessFeature),
			  m_sort(sort),
			  m_submission(submission),
			  m_deviceState(deviceState),
			  m_sceneTargets(sceneTargets),
			  m_streams(streams),
			  m_assets(assets),
			  m_temporal(temporal),
			  m_scene(scene),
			  m_data(data),
			  m_peerVisibility(peerVisibility) {}

		void setSceneRenderingSuspended(bool suspended) { m_suspendSceneRendering = suspended; }
		MaterialHandle getMaterialHandle(uint32_t slot) const { return m_assets.getMaterialHandle(slot); }
		SceneUploadResult commitSceneUploadPlan(IndirectLighting& gi, const SceneAsset& asset, const SceneUploadPlan& plan,
		                                        rhi::CommandBuffer& cmd);
		void uploadGltfModelBatch(const GltfModel& model,
		                          std::span<const uint32_t> textureIndices,
		                          std::span<const uint32_t> materialIndices,
		                          std::span<const uint32_t> meshIndices,
		                          GltfUploadResult& ioResult,
		                          rhi::CommandBuffer& cmd);

		void initializeGltfUploadResult(const GltfModel& model, GltfUploadResult& outResult) const
		{
			m_assets.initializeGltfUploadResult(model, outResult);
		}

		void destroyGltfResources(const GltfUploadResult& result);
		// Recording boundary only. A non-null diagnostic rejects this publication.
		[[nodiscard]] const char* applyRuntimeUpdate(IndirectLighting& gi, SceneAsset& asset, const SceneUploadResult& binding,
		                                            RuntimeSceneUpdate changes);
		void waitForIdle();
		void waitForRuntimeSceneReaders();


		void executeUploadCommand(std::function<void(rhi::CommandBuffer&)> uploadFn);

		void reportSubmittedSceneStats() const;
		void validateSceneRegistry();
		[[nodiscard]] bool isExperimentalMeshletPathEnabled() const { return m_geometryFeature.enableExperimentalMeshletPath; }

		[[nodiscard]] bool isMeshletRenderingActive() const
		{
			return m_geometryFeature.enableExperimentalMeshletPath && m_geometryFeature.meshletBuffer.getMeshletCount() > 0u
				&& (m_geometryFeature.streamed || m_geometryFeature.meshletBuffer.getMeshletIndexBufferRHIHandle().isValid());
		}

		// Stable RHI handles for the scene's shadow packed vertex/index buffers (rebound
		// when the active upload result changes). Consumed by CSM / shadow-atlas passes.

		[[nodiscard]] bool tryGetMeshHandleForDrawIndex(uint32_t drawIndex, MeshHandle& outHandle) const;
		[[nodiscard]] std::span<const uint32_t> getOpaqueDrawIndices() const;
		[[nodiscard]] std::span<const uint32_t> getAlphaTestDrawIndices() const;
		[[nodiscard]] std::span<const uint32_t> getTransparentDrawIndices() const;
		[[nodiscard]] MeshPool& getMeshPool() { return m_geometryFeature.sceneMeshPool; }
		[[nodiscard]] const MeshPool& getMeshPool() const { return m_geometryFeature.sceneMeshPool; }
		[[nodiscard]] SceneResources& getSceneResources() { return m_sceneResources; }
		[[nodiscard]] const SceneResources& getSceneResources() const { return m_sceneResources; }

		void rebuildRenderScene(const GltfModel& model, const GltfUploadResult& uploadResult,
		                           rhi::CommandBuffer& cmd);
		void rebuildRenderScene(const SceneAsset& asset,
		                           const SceneUploadPlan& plan,
		                           const SceneUploadResult& uploadResult,
		                           rhi::CommandBuffer& cmd);
		void beginSceneReplacement();
		void commitSubmittedSceneTransformHistory();
		void clearRenderScene();
		void flushPendingMeshletUpload();
		void uploadPendingMeshletsAfterIdle();
		void recordSceneUpload(rhi::CommandBuffer& cmd);
		void flushPendingSceneUploads();
		void advanceSceneTopologyVersion();
		void advanceShadowContentVersion();
		void markPersistentDrawDirty(uint32_t drawIndex);
		[[nodiscard]] std::vector<DirtyRange> buildPersistentDrawDirtyRanges() const;
		void preparePersistentDrawData();
		void uploadPersistentDrawData(uint32_t frameIndex);
		void refreshSceneView();
		void clearShadowPackedBufferMirrors();
		void finishSceneBuild(rhi::CommandBuffer&, bool);
		void installResourceBindings() noexcept;
		SceneResources m_sceneResources{};
		SceneResourceBinding m_sceneResourceBinding{m_sceneResources};
		MeshResourceBindingAdapter m_sceneMeshResourceBinding{m_geometryFeature.sceneMeshPool};
		LightResourceBindingAdapter m_sceneLightResourceBinding{m_lightingFeature.sceneLightResources};
		std::vector<PersistentDrawFrameUploadState> m_persistentDrawFrameUploads;
		std::optional<MaterialPreview>
			m_materialPreview;
		void updateInstanceTransform(uint32_t instanceIndex, const glm::mat4& transform);
		void markRuntimeDrawDirty(uint32_t draw);
		void applyMaterialPreview(const std::optional<MaterialPreview>& preview);
		std::vector<rhi::BufferHandle> m_rhiStagingBuffers;
		bool m_suspendSceneRendering{false};
	};

	class PipelineLifecycle : public FrameTypes
	{
	public:
		RenderPath activePath{RenderPath::raster};
		bool activeReferenceGuides{};
		void buildGraph(RenderPath path);
		void selectGraph(RenderPath path);
		void compose(PassExecutor& graph, VisibilityFrameData& visibilityFrame, RenderPath path);
		void compile(PassExecutor& graph);
		void createScreenPasses(const RenderFrameTargets& frame)
		{
			m_screenSpaceFeature.createPasses({m_submission, m_sceneTargets, m_deviceState}, frame, m_surfaceFeature.hiZDepthPyramid);
		}
		PipelineResources& m_pipelineResources;
		GeometryFeature& m_geometryFeature;
		SurfaceFeature& m_surfaceFeature;
		ShadowFeature& m_shadowFeature;
		LightingFeature& m_lightingFeature;
		ScreenSpaceFeature& m_screenSpaceFeature;
		FramePolicy& m_policy;
		RadianceCacheFeature& m_radianceCacheFeature;
		RayResources*& m_rays;
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;
		DebugDrawFeature& m_debugDrawFeature;
		VisibilitySortFeature& m_sort;
		FurnaceResources& m_furnace;
		FrameSubmission& m_submission;
		RasterDeviceState& m_deviceState;
		SceneTargetAccess& m_sceneTargets;
		CullingStreams& m_streams;
		RasterTables& m_tables;
		TemporalBindings& m_temporal;
		GPUScene& m_scene;
		const GraphRecipe& m_program;
		PassGenerations& m_plans;
		FrameState& m_data;
		SceneUpdates& m_peerScene;
		LightingSetup& m_peerLighting;
		IndirectLighting& m_peerGi;
		OverlayInteraction& m_peerUi;
		VisibilitySetup& m_peerVisibility;
		FramePreparation& m_peerFrame;

		PipelineLifecycle(PipelineResources& pipelineResources,
			GeometryFeature& geometryFeature,
			SurfaceFeature& surfaceFeature,
			ShadowFeature& shadowFeature,
			LightingFeature& lightingFeature,
			ScreenSpaceFeature& screenSpaceFeature,
			FramePolicy& policy,
			RadianceCacheFeature& radianceCacheFeature,
			RayResources*& rays,
			ReconstructionFeature& reconstructionFeature,
			PostProcessFeature& postProcessFeature,
			DebugDrawFeature& debugDrawFeature,
			VisibilitySortFeature& sort,
			FurnaceResources& furnace,
			FrameSubmission& submission,
			RasterDeviceState& deviceState,
			SceneTargetAccess& sceneTargets,
			CullingStreams& streams,
			RasterTables& tables,
			TemporalBindings& temporal,
			GPUScene& scene,
			const GraphRecipe& program,
			PassGenerations& plans,
			FrameState& data,
			SceneUpdates& peerScene,
			LightingSetup& peerLighting,
			IndirectLighting& peerGi,
			OverlayInteraction& peerUi,
			VisibilitySetup& peerVisibility,
			FramePreparation& peerFrame) noexcept
			: m_pipelineResources(pipelineResources),
			  m_geometryFeature(geometryFeature),
			  m_surfaceFeature(surfaceFeature),
			  m_shadowFeature(shadowFeature),
			  m_lightingFeature(lightingFeature),
			  m_screenSpaceFeature(screenSpaceFeature),
			  m_policy(policy),
			  m_radianceCacheFeature(radianceCacheFeature),
			  m_rays(rays),
			  m_reconstructionFeature(reconstructionFeature),
			  m_postProcessFeature(postProcessFeature),
			  m_debugDrawFeature(debugDrawFeature),
			  m_sort(sort),
			  m_furnace(furnace),
			  m_submission(submission),
			  m_deviceState(deviceState),
			  m_sceneTargets(sceneTargets),
			  m_streams(streams),
			  m_tables(tables),
			  m_temporal(temporal),
			  m_scene(scene),
			  m_program(program),
			  m_plans(plans),
			  m_data(data),
			  m_peerScene(peerScene),
			  m_peerLighting(peerLighting),
			  m_peerGi(peerGi),
			  m_peerUi(peerUi),
			  m_peerVisibility(peerVisibility),
			  m_peerFrame(peerFrame) {}

		void init(void* window, rhi::Surface& surface, bool vSync, std::unique_ptr<ScreenOverlay> overlay = {});
		// H04: initialize the full pipeline graph without a window/Surface/Swapchain;
		// Present and ImGui passes are disabled.
		void initHeadless(rhi::Extent2D extent, rhi::TextureFormat format);
		void shutdown(rhi::Surface& surface);
		void shutdownHeadless();
		void resize(rhi::Extent2D size);
		void validateProgram(rhi::Surface* surface);
		void initRendererResources();
		[[nodiscard]] RasterPipelineLifecycle rasterPipelines() { return {m_submission, m_tables, m_streams, m_pipelineResources, m_surfaceFeature, m_shadowFeature, m_debugDrawFeature, m_geometryFeature}; }
		void initRendererPipelines();
		void shutdownInternal(rhi::Surface* surface);
		[[nodiscard]] IndirectLightingLifecycle indirectLightingLifecycle();
		void initIndirectLightingResources();
		void shutdownIndirectLightingResources();
		void resizeIndirectLightingResources();
		void bindIndirectLightingPassResources(PassExecutor& graph);
		void initIndirectLightingPipelines();
		void shutdownIndirectLightingPipelines();
		void updateIndirectLightingDescriptors(uint32_t frameIndex);
		// Wave 9: lighting-input (set LSetTextures) and lighting-scene (set LSetScene) are RHI
		// ArgumentLayouts + owned ArgumentTables. The coarse-culling set (point/spot + clustered)
		// is likewise RHI; its 9 light-resource buffers are mirrored as owned=false RHI handles.
		// Stable light-resource buffer handles (owned=false) consumed by the lighting-input set.
		// Fullscreen graphics pipelines now live in the device pipeline registry; only
		// their handles are tracked here.
		// Wave 9: AO/SSR sets are RHI ArgumentLayouts + owned/temporary ArgumentTables.
		// AO uses persistent argument tables; SSR builds frame-local tables.
		// SSR denoise reuses m_screenSpaceFeature.aoArgumentLayout (2 sampled + 1 storage, compute).
	};

	class LightingSetup : public FrameTypes
	{
	public:
		void syncLightingPassBindings(uint32_t frameIndex);
		SurfaceFeature& m_surfaceFeature;
		ShadowFeature& m_shadowFeature;
		LightingFeature& m_lightingFeature;
		ScreenSpaceFeature& m_screenSpaceFeature;
		FramePolicy& m_policy;
		RadianceCacheFeature& m_radianceCacheFeature;
		RayResources* const& m_rays;
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;
		FrameSubmission& m_submission;
		RasterDeviceState& m_deviceState;
		SceneTargetAccess& m_sceneTargets;
		LightUniforms& m_uniforms;
		RasterTables& m_tables;
		TemporalBindings& m_temporal;
		FrameState& m_data;
		SceneUpdates& m_peerScene;
		VisibilitySetup& m_peerVisibility;

		LightingSetup(SurfaceFeature& surfaceFeature,
			ShadowFeature& shadowFeature,
			LightingFeature& lightingFeature,
			ScreenSpaceFeature& screenSpaceFeature,
			FramePolicy& policy,
			RadianceCacheFeature& radianceCacheFeature,
			RayResources* const& rays,
			ReconstructionFeature& reconstructionFeature,
			PostProcessFeature& postProcessFeature,
			FrameSubmission& submission,
			RasterDeviceState& deviceState,
			SceneTargetAccess& sceneTargets,
			LightUniforms& uniforms,
			RasterTables& tables,
			TemporalBindings& temporal,
			FrameState& data,
			SceneUpdates& peerScene,
			VisibilitySetup& peerVisibility) noexcept
			: m_surfaceFeature(surfaceFeature),
			  m_shadowFeature(shadowFeature),
			  m_lightingFeature(lightingFeature),
			  m_screenSpaceFeature(screenSpaceFeature),
			  m_policy(policy),
			  m_radianceCacheFeature(radianceCacheFeature),
			  m_rays(rays),
			  m_reconstructionFeature(reconstructionFeature),
			  m_postProcessFeature(postProcessFeature),
			  m_submission(submission),
			  m_deviceState(deviceState),
			  m_sceneTargets(sceneTargets),
			  m_uniforms(uniforms),
			  m_tables(tables),
			  m_temporal(temporal),
			  m_data(data),
			  m_peerScene(peerScene),
			  m_peerVisibility(peerVisibility) {}

		[[nodiscard]] shaderio::ShadowUniforms* getShadowUniformsData()
		{
			return m_shadowFeature.csmShadowResources.getShadowUniformsData();
		}
		[[nodiscard]] const shaderio::ShadowUniforms* getShadowUniformsData() const
		{
			return m_shadowFeature.csmShadowResources.getShadowUniformsData();
		}
		[[nodiscard]] CSMShadowResources& getCSMShadowResources() { return m_shadowFeature.csmShadowResources; }
		[[nodiscard]] const CSMShadowResources& getCSMShadowResources() const { return m_shadowFeature.csmShadowResources; }

		[[nodiscard]] rhi::TextureViewHandle getCSMCascadeViewHandle(uint32_t cascadeIndex) const
		{
			return cascadeIndex < m_shadowFeature.csmCascadeViewHandles.size()
				       ? m_shadowFeature.csmCascadeViewHandles[cascadeIndex]
				       : rhi::TextureViewHandle{};
		}

		[[nodiscard]] rhi::TextureViewHandle getShadowMapView() const
		{
			return m_shadowFeature.csmCascadeArrayViewHandle;
		}

		[[nodiscard]] PipelineHandle getCSMShadowPipelineHandle() const
		{
			return m_shadowFeature.pipelines.getCSMShadowPipelineHandle();
		}

		[[nodiscard]] bool getIBLEnvironmentLoaded() const { return m_lightingFeature.iblEnvironmentLoaded; }
		[[nodiscard]] bool getIBLUsingFallback() const { return m_lightingFeature.iblUsingFallback; }

		[[nodiscard]] bool isIBLEnvironmentEnabledForFlax() const { return m_lightingFeature.cachedIBLEnvironmentEnabled; }
		[[nodiscard]] float getIBLEnvironmentIntensityForFlax() const { return m_cachedIBLEnvironmentIntensity; }
		[[nodiscard]] rhi::TextureFormat getIBLEnvironmentFormat() const;

		[[nodiscard]] rhi::Extent2D getIBLEnvironmentExtent() const
		{
			return rhi::Extent2D{m_lightingFeature.iblEnvironmentExtent.width, m_lightingFeature.iblEnvironmentExtent.height};
		}

		[[nodiscard]] uint32_t getIBLEnvironmentMipCount() const { return m_lightingFeature.iblEnvironmentMipCount; }
		[[nodiscard]] uint64_t getIBLEnvironmentEstimatedBytes() const { return m_lightingFeature.iblEnvironmentEstimatedBytes; }
		[[nodiscard]] const std::string& getIBLEnvironmentPath() const { return m_lightingFeature.iblEnvironmentPath; }
		[[nodiscard]] const std::string& getIBLEnvironmentStatus() const { return m_lightingFeature.iblEnvironmentStatus; }

		[[nodiscard]] rhi::ArgumentTableHandle getLightCoarseCullingArgumentTable(uint32_t frameIndex) const
		{
			return frameIndex < m_lightingFeature.lightCoarseCullingArgumentTables.size()
				       ? m_lightingFeature.lightCoarseCullingArgumentTables[frameIndex]
				       : rhi::ArgumentTableHandle{};
		}

		[[nodiscard]] rhi::ArgumentTableHandle getCurrentLightCullingArgumentTable() const;

		[[nodiscard]] rhi::BufferHandle getClusterStatsReadbackBufferHandle(
			uint32_t frameIndex) const
		{
			return m_lightingFeature.lightResources.getClusterStatsReadbackBuffer(frameIndex);
		}

		// Stats buffer (binding 8) registered as owned=false handle alongside the coarse-culling table.
		[[nodiscard]] rhi::BufferHandle getClusterStatsBufferHandle(uint32_t frameIndex) const
		{
			const size_t idx = static_cast<size_t>(frameIndex) * 9u + 8u;
			return idx < m_lightingFeature.lightCoarseCullingBufferHandles.size()
				       ? m_lightingFeature.lightCoarseCullingBufferHandles[idx]
				       : rhi::BufferHandle{};
		}

		// --- Pure ray-traced GI (RTGI) ---

		// P0-2: emissive instances available for area-light NEE (0 = feature off, hit emission only).
		[[nodiscard]] uint32_t getEmissiveLightCount() const
		{
			return m_rays ? m_rays->scene.geometryMaterialDB.getEmissiveLightCount() : 0u;
		}
		[[nodiscard]] rhi::BufferHandle getEmissiveLightBuffer() const
		{
			return m_rays ? m_rays->scene.geometryMaterialDB.getEmissiveLightBuffer() : rhi::BufferHandle{};
		}

		// Step 6 unified indirect (T027). Null when the offline MSC kernel was not built.

		[[nodiscard]] uint32_t getActivePointLightCount() const { return m_lightingFeature.lightResources.getActivePointLightCount(); }
		[[nodiscard]] uint64_t getLightContentKey() const { return m_lightingFeature.lightResources.getLightContentKey(); }

		// RTGI hit-shading light buffers (T2.3).
		[[nodiscard]] rhi::BufferHandle getRTGIPointLightBuffer(uint32_t frameIndex) const
			{ return m_lightingFeature.lightResources.getPointLightBuffer(frameIndex); }
		[[nodiscard]] rhi::BufferHandle getRTGISpotLightBuffer(uint32_t frameIndex) const
			{ return m_lightingFeature.lightResources.getSpotLightBuffer(frameIndex); }

		// Monotonically increasing temporal frame counter (never the frames-in-flight ring index).

		// ArgumentTable wrapping the per-frame lighting-scene descriptor set (set LSetScene).
		[[nodiscard]] rhi::ArgumentTableHandle getLightingSceneArgumentTable(uint32_t frameIndex) const
		{
			return frameIndex < m_lightingFeature.lightingSceneArgumentTables.size()
				       ? m_lightingFeature.lightingSceneArgumentTables[frameIndex]
				       : rhi::ArgumentTableHandle{};
		}

		// ArgumentTable wrapping the GBuffer/lighting-input texture set (set LSetTextures).
		[[nodiscard]] rhi::ArgumentTableHandle getLightingInputArgumentTable(uint32_t frameIndex) const
		{
			return frameIndex < m_lightingFeature.lightingInputArgumentTables.size()
				       ? m_lightingFeature.lightingInputArgumentTables[frameIndex]
				       : rhi::ArgumentTableHandle{};
		}

		// Same layout as getLightingInputArgumentTable, except that the view at
		// kLightPassSceneColorHdrIndex is a read-only substitute. The lighting
		// pass renders into that target, and its fragment entry point (fragmentHdrMain)
		// never samples that index, so this keeps the descriptor set legal while the
		// target is a live colour attachment.
		[[nodiscard]] rhi::ArgumentTableHandle getLightingOpaqueInputArgumentTable(uint32_t frameIndex) const
		{
			return frameIndex < m_lightingFeature.lightOpaqueInputArgumentTables.size()
				       ? m_lightingFeature.lightOpaqueInputArgumentTables[frameIndex]
				       : rhi::ArgumentTableHandle{};
		}

		// rhi-typed render targets for the fullscreen screen-space passes (skybox, etc.),
		// so passes consume only public RHI handles from m_data.m_frameTargets.
		void initCSMShadowResources();
		void shutdownCSMShadowResources();
		void publishShadowLightingSnapshot() noexcept;
		void updateCSMShadowMatrices(const RenderParams& params);
		void initLightingResources();
		void shutdownLightingResources();
		void initIBLResources();
		void shutdownIBLResources();
		void updateSceneLights(IndirectLighting& gi, PipelineLifecycle& life, const RenderParams& params, uint32_t frameIndex, bool clusteredLighting);
		void updateLightingArgumentTable(IndirectLighting& gi,
			uint32_t frameIndex, const FlaxGIOutputSnapshot& flaxOutput);
		[[nodiscard]] LightingPipelineLifecycle lightingPipelines()
		{
			return {m_submission, m_sceneTargets, m_surfaceFeature, m_lightingFeature, m_reconstructionFeature, m_postProcessFeature};
		}
		void initLightingPipelines();
		void shutdownLightingPipelines();
		float m_cachedIBLEnvironmentIntensity{1.0f};
	};

	class IndirectLighting : public FrameTypes
	{
	public:
		void syncRTGIDenoisePassBindings();
		struct RTGITraceInputs
		{
			rhi::BufferHandle instanceBuffer{};
			rhi::BufferHandle geometryVertexArena{};
			rhi::BufferHandle geometryIndexArena{};
			rhi::BufferHandle pointLightBuffer{};
			rhi::BufferHandle spotLightBuffer{};
			rhi::SamplerHandle linearRepeatSampler{};
			uint32_t activePointLightCount{};
			bool taaHistoryWrittenThisFrame{};
			bool sharcActive{};
			bool sharcPairViewRequested{};
		};
		void syncRTGITracePassBindings(const RTGITraceInputs& inputs);
		struct SHaRCUpdateInputs
		{
			rhi::SamplerHandle linearRepeatSampler{};
			rhi::BufferHandle pointLightBuffer{};
			rhi::BufferHandle spotLightBuffer{};
			rhi::BufferHandle emissiveLightBuffer{};
			uint32_t emissiveLightCount{};
			uint32_t activePointLightCount{};
			bool sharcActive{};
			bool furnaceEnabled{};
			bool furnaceNormalMode{};
		};
		void syncSHaRCUpdatePassBindings(const SHaRCUpdateInputs& inputs);
		struct SHaRCResolveInputs
		{
			bool active{};
			bool pairViewRequested{};
		};
		void syncSHaRCResolvePassBindings(const SHaRCResolveInputs& inputs);
		struct FlaxDDGIInputs
		{
			float iblEnvironmentIntensity{};
			bool iblEnvironmentEnabled{};
		};
		void syncFlaxDDGIPassBindings(const FlaxDDGIInputs& inputs);
		struct GlobalSDFInputs
		{
			bool ddgiProbeDataPathEnabled{};
			bool flaxStyleDDGIRequested{};
		};
		void syncGlobalSDFPassBindings(const GlobalSDFInputs& inputs);
		struct DDGIDebugInputs
		{
			bool flaxStyleDDGIRequested{};
			bool ddgiProbeDataPathEnabled{};
		};
		void syncDDGIDebugPassBindings(const DDGIDebugInputs& inputs);
		[[nodiscard]] RendererSupport rendererSupport() const;
		GeometryFeature& m_geometryFeature;
		LightingFeature& m_lightingFeature;
		FramePolicy& m_policy;
		RadianceCacheFeature& m_radianceCacheFeature;
		RayResources* const& m_rays;
		ReconstructionFeature& m_reconstructionFeature;
		DebugDrawFeature& m_debugDrawFeature;
		FurnaceResources& m_furnace;
		FrameSubmission& m_submission;
		SceneTargetAccess& m_sceneTargets;
		SceneTransfers& m_assets;
		GPUScene& m_scene;
		RendererType m_product;
		FrameState& m_data;
		SceneUpdates& m_peerScene;
		LightingSetup& m_peerLighting;
		OverlayInteraction& m_peerUi;

		IndirectLighting(GeometryFeature& geometryFeature,
			LightingFeature& lightingFeature,
			FramePolicy& policy,
			RadianceCacheFeature& radianceCacheFeature,
			RayResources* const& rays,
			ReconstructionFeature& reconstructionFeature,
			DebugDrawFeature& debugDrawFeature,
			FurnaceResources& furnace,
			FrameSubmission& submission,
			SceneTargetAccess& sceneTargets,
			SceneTransfers& assets,
			GPUScene& scene,
			RendererType product,
			FrameState& data,
			SceneUpdates& peerScene,
			LightingSetup& peerLighting,
			OverlayInteraction& peerUi) noexcept
			: m_geometryFeature(geometryFeature),
			  m_lightingFeature(lightingFeature),
			  m_policy(policy),
			  m_radianceCacheFeature(radianceCacheFeature),
			  m_rays(rays),
			  m_reconstructionFeature(reconstructionFeature),
			  m_debugDrawFeature(debugDrawFeature),
			  m_furnace(furnace),
			  m_submission(submission),
			  m_sceneTargets(sceneTargets),
			  m_assets(assets),
			  m_scene(scene),
			  m_product(product),
			  m_data(data),
			  m_peerScene(peerScene),
			  m_peerLighting(peerLighting),
			  m_peerUi(peerUi) {}

		[[nodiscard]] bool loadDDGIMeshSDF(const std::filesystem::path& path, std::string& outError);
		void setDDGIEnabled(bool enabled);
		[[nodiscard]] bool isDDGIEnabled() const { return getDDGIConfig().enabled; }
		[[nodiscard]] bool isFlaxStyleDDGIRequested() const
		{
			return getDDGIConfig().enabled;
		}
		[[nodiscard]] bool isDDGIProbeDataPathEnabled() const
		{
			// RTGI and Reference PT both replace the DDGI probe data path (FlaxDDGI / global SDF);
			// keep FlaxDDGI only as the non-RT software fallback.
			if (isRTGIEnabled() || m_policy.introSchedule.mode == IntroMode::Reference)
				return false;
			return getDDGIConfig().enabled;
		}
		[[nodiscard]] bool isGlobalSurfaceAtlasRequested() const
		{
			if (isRTGIEnabled())
				return false;
			const DDGIConfig& config = getDDGIConfig();
			return config.enabled && config.enableGlobalSurfaceAtlas;
		}
		void resetDDGIHistory();
		void setEditableDDGIConfig(const DDGIConfig& config);
		[[nodiscard]] FlaxGIDebugStatus getFlaxGIDebugStatus() const;
		[[nodiscard]] FlaxGIDebugSnapshot getFlaxGIDebugSnapshot() const;
		[[nodiscard]] FlaxGIDebugViewSet getFlaxGIDebugViewSet() const;
		[[nodiscard]] FlaxGIOutputSelection getFlaxDDGIPublishedOutputSelection() const;
		[[nodiscard]] FlaxDDGIResources& getFlaxDDGIResources() { return m_radianceCacheFeature.flaxDDGIResources; }
		[[nodiscard]] const FlaxDDGIResources& getFlaxDDGIResources() const { return m_radianceCacheFeature.flaxDDGIResources; }

		void disarmFlaxSingleStep();
		void rebuildSurfaceAtlasObjects();

		bool frontierRays(struct FrontierRayInput&) const;
		std::vector<rhi::TextureViewHandle> rtTextureViews() const;
		void ensureRayTracingScene();
		bool rebuildRayTracingScene(const SceneUploadResult& upload,
		                            const char* logTag);
		[[nodiscard]] GPUGeometryMaterialDB::MaterialResolve resolveRTMaterialForDraw(
			const SceneUploadResult::SceneDrawRecord& drawRecord, const MeshRecord& mesh,
			const SceneUploadResult* upload) const;
		[[nodiscard]] TemporalSurfaceHistory& getTemporalSurfaceHistory() { return m_reconstructionFeature.history.surface; }
		[[nodiscard]] const TemporalSurfaceHistory& getTemporalSurfaceHistory() const { return m_reconstructionFeature.history.surface; }

		[[nodiscard]] const SignalReconstruction& getSignalReconstruction() const { return m_reconstructionFeature.signalReconstruction; }
		[[nodiscard]] SignalReconstruction& getSignalReconstruction() { return m_reconstructionFeature.signalReconstruction; }
		[[nodiscard]] const RadianceCache& getRadianceCache() const { return m_radianceCacheFeature.radianceCache; }
		[[nodiscard]] RadianceCache& getRadianceCache() { return m_radianceCacheFeature.radianceCache; }
		[[nodiscard]] const RayScheduler& getRayScheduler() const { return m_policy.rayScheduler; }
		[[nodiscard]] RayScheduler& getRayScheduler() { return m_policy.rayScheduler; }
		[[nodiscard]] bool isHybridRTDirectLightingActive() const
		{
			return m_rays && m_policy.introSchedule.mode != IntroMode::Reference
				&& getDDGIConfig().hybridRTDirectLightingEnabled
				&& m_rays->passes.stochasticDirectLightFeature.isDirectLightReady()
				&& m_rays->scene.asManager.isValid()
				&& !isRTGIFurnaceEnabled();
		}
		[[nodiscard]] bool isRTAOActive() const
		{
			return m_rays && m_policy.introSchedule.mode != IntroMode::Reference
				&& getDDGIConfig().rtaoEnabled
				&& !isRTGIEnabled()
				&& m_rays->passes.stochasticDirectLightFeature.isRTAOReady()
				&& m_rays->scene.asManager.isValid();
		}
		// Bitmask of debug signals actively available for the in-viewport DebugView compositor:
		// bit0 = RTGI diffuse, bit1 = RT reflections, bit2 = Stochastic RT direct lighting,
		// bit3 = SHaRC cache, bit4 = RTAO, bit5 = Reference PT accumulator
		// bit7 = analytic local lights present (DebugView modes 21..23).
		[[nodiscard]] uint32_t getActivePTDebugSignalMask() const;
		[[nodiscard]] bool sharcPairViewRequested() const;
		[[nodiscard]] bool isSHaRCActive() const
		{
			return m_rays && m_policy.introSchedule.mode != IntroMode::Reference
				&& getDDGIConfig().radianceCacheEnabled
				&& isRTGIEnabled()
				&& !isRTGIFurnaceEnabled();
		}
		// Feature 002 T024/T026: creates the SHaRC cache buffers/pipelines. Must run at a frame boundary
		// (no command buffer recording) because it allocates persistent GPU objects and argument tables.
		bool ensureSHaRCResources();
		// Substitute accounting (SC-007 / SC-009): passes report whether the frame schedule let
		// them record. Cumulative for the session; the metrics window diffs nothing because the
		// question ("does Step N run the raster shadow pass at all?") is answered by 0 vs non-zero.
		void noteSubstituteExecuted(RTSubstituteWork substitute) noexcept
		{
			++m_policy.substituteCounters.executed[static_cast<uint32_t>(substitute)];
		}
		void noteSubstituteSuppressed(RTSubstituteWork substitute) noexcept
		{
			++m_policy.substituteCounters.suppressed[static_cast<uint32_t>(substitute)];
		}
		[[nodiscard]] const RTSubstituteCounters& getSubstituteCounters() const noexcept
		{
			return m_policy.substituteCounters;
		}
		// The metrics window reports work done *inside the window*, not including the startup
		// frame that is recorded before the automation schedule is applied.
		void resetSubstituteCounters() noexcept { m_policy.substituteCounters = {}; }

		[[nodiscard]] RTHybridTelemetry& getHybridTelemetry() noexcept { return m_policy.hybridTelemetry; }
		[[nodiscard]] const RTHybridTelemetry& getHybridTelemetry() const noexcept
		{
			return m_policy.hybridTelemetry;
		}
		[[nodiscard]] SHaRCRenderer& getSHaRCRenderer() { return m_radianceCacheFeature.sharcRenderer; }
		[[nodiscard]] const SHaRCRenderer& getSHaRCRenderer() const { return m_radianceCacheFeature.sharcRenderer; }

		// True when at least one active pass traces rays against the scene acceleration
		// structure this frame (RTGI diffuse/specular, Stochastic RT direct lighting,
		// RTAO, or FlaxDDGI hardware-RT probes). A plain raster/software-GI session keeps
		// this false so it never pays BLAS compaction, TLAS builds, or RT geometry packing
		// -- and GPU captures of such a frame contain no acceleration-structure work for
		// external tools to choke on.
		[[nodiscard]] bool needsRayTracingScene() const;
		[[nodiscard]] bool isRTGIEnabled() const;
		using RTGITraceTables = demo::RTGITraceTables;
		[[nodiscard]] RTGITraceTables acquireRTGITraceArgumentTables(
			uint32_t frameIndex,
			uint32_t passVariantIndex,
			rhi::TextureViewHandle environmentView,
			rhi::TextureViewHandle gbufferPackedView,
			rhi::TextureViewHandle sceneDepthView,
			rhi::BufferHandle instanceShadingBuffer,
			rhi::TextureViewHandle gbuffer0View,
			rhi::BufferHandle vertexArenaBuffer,
			rhi::BufferHandle indexArenaBuffer,
			rhi::BufferHandle pointLightBuffer,
			rhi::BufferHandle spotLightBuffer,
			rhi::TextureViewHandle prevHDRView,
			rhi::AccelerationStructureHandle tlas,
			rhi::TextureViewHandle prevDepthView,
			rhi::BufferHandle materialBuffer,
			rhi::BufferHandle activeReflectionTilesBuffer,
			rhi::BufferHandle radianceCacheReadBuffer,
			rhi::BufferHandle radianceCacheWriteBuffer,
			rhi::BufferHandle sharcHashEntriesBuffer,
			std::span<const rhi::TextureViewHandle> bindlessMaterialTextures,
			rhi::TextureViewHandle outputView,
			// u3: the unified indirect kernel's specular output (T027). The legacy kernels ignore it,
			// but the shared UAV layout needs a valid binding.
			rhi::TextureViewHandle specularOutputView,
			rhi::SamplerHandle linearSampler,
			rhi::BufferHandle cbvBuffer,
			uint64_t cbvOffset,
			uint64_t cbvSize);
		void prepareLightingFrame();
		void prepareProbeFrame(const RenderParams& params);
		void publishDirectInputs(uint32_t currentFrameIndex);
		[[nodiscard]] bool accelerationReady() const { return m_rays && m_rays->scene.asManager.isValid(); }
		[[nodiscard]] AccelerationStructureManager& getASManager() { return m_rays->scene.asManager; }
		[[nodiscard]] const AccelerationStructureManager& getASManager() const { return m_rays->scene.asManager; }
		[[nodiscard]] rhi::BufferHandle getRTGIInstanceBuffer() const;

		[[nodiscard]] rhi::BufferHandle getRTGeometryVertexArena() const;
		[[nodiscard]] rhi::BufferHandle getRTGeometryIndexArena() const;

		// White-furnace energy check (MGIP_RTGI_FURNACE=1). Traces against a uniform
		// white environment with the sun off and a near-zero ray length so every ray
		// misses; the irradiance estimator must then return E = PI * L on every shaded
		// pixel. Verifies the T0.1 cosine-sampling PI convention end to end on the GPU.
		[[nodiscard]] bool isRTGIFurnaceEnabled() const;
		// "hit" variant: rays hit real geometry whose instance albedo is forced to
		// white, so a white hit must return the same radiance as the white sky (E=PI).
		[[nodiscard]] bool isRTGIFurnaceHitMode() const;
		// "hitgray" diagnostic: hit geometry with albedo forced to 0.5 (E must drop below PI).
		[[nodiscard]] bool isRTGIFurnaceGrayAlbedo() const;
		// "normal" diagnostic: real env/sun/instance buffer, no furnace overrides.
		[[nodiscard]] bool isRTGIFurnaceNormalMode() const;
		// 0 = real material albedo, 1 = forced white, 2 = forced strongly tinted. Drives the
		// white / coloured furnace checks (env MGIP_RTGI_FURNACE=hitcolor or RTGI debug view).
		[[nodiscard]] uint32_t getRTGIFurnaceAlbedoOverride() const;
		[[nodiscard]] rhi::TextureViewHandle getRTGIFurnaceEnvironmentView();
		[[nodiscard]] rhi::BufferHandle getRTGIFurnaceWhiteInstanceBuffer();
		void maybeRecordRTGIFurnaceReadback(rhi::CommandBuffer& cmd, uint64_t frameNumber);

		// Builds the SSR compute set (gbuffer/depth/history sampled images + ssrRaw storage image
		// + the caller's camera UBO slice). The returned handle is a persistent per-frame-slot
		// ArgumentTable that is only rewritten when a binding source changes, so repeated steady
		// frames allocate nothing. Safe to hold for the slot's lifetime; the device owns the table.
		// DDGI (Wave D1-2): config gate for the FlaxDDGI / Global SDF fallback passes.
		[[nodiscard]] const DDGIConfig& getDDGIConfig() const { return m_radianceCacheFeature.ddgiConfig; }
		// Global SDF volume access for FlaxDDGI SDF fallback tracing.
		void syncGlobalSDFPassBindings();
		void syncDDGIDebugPassBindings();
		void syncSHaRCResolvePassBindings();
		void syncRTGITracePassBindings(uint32_t frameIndex);
		void syncSHaRCUpdatePassBindings(uint32_t frameIndex);
		void syncFlaxDDGIPassBindings();
		void initDDGIResources();
		void shutdownDDGIResources();
		void initFlaxDDGIResources();
		void shutdownFlaxDDGIResources();
		void clearDDGIMeshSDF();
		std::unique_ptr<ReferenceResources> m_rtReference;
		void setIntroSchedule(const IntroFrameSchedule& schedule);
		[[nodiscard]] const IntroFrameSchedule& getIntroSchedule() const { return m_policy.introSchedule; }
		// A314: the passes read this instead of asking this class for the binding environment.

		// A301: visibility module inputs for the frame being recorded.

		[[nodiscard]] bool isIntroReferenceAvailable() const;
		[[nodiscard]] ReferenceAccumulatorState getIntroReferenceState() const { return m_reconstructionFeature.history.frame.reference; }
		void setIntroReferenceTargetSamples(uint32_t samples);
		void setReferenceSampling(uint32_t seed, uint32_t blockSize, uint32_t output, bool restart);
		void setIntroReferenceMaxBounces(uint32_t bounces);
		void resetIntroReferenceAccumulation() { m_reconstructionFeature.history.frame.reference.restartedThisFrame = true; }
		void setPTDebugQuadConfig(const PTDebugQuadConfig& config);

		[[nodiscard]] ScreenOverlay::TextureID getPTDebugQuadTextureId() const { return m_rtReference ? m_rtReference->m_ptDebugQuadTextureId : ScreenOverlay::TextureID{}; }
		void recordPTDebugQuad(const struct PassContext& context);

		// Feature 002 T016: records the built-in reference path tracer for this frame. Returns false
		// when the pass is not scheduled, converged, or its resources are not ready, so the caller can
		// report an early-out instead of silently dispatching into nothing.

		bool recordIntroReference(const struct PassContext& context);



		void updateRTSchedule();
		// DDGI (Wave D1-2): Global SDF clear/compose/mipmap compute pass.
		// Software DDGI fallback (FlaxDDGI + Global SDF).

		// Flax DDGI (FGI-042): cascaded probe resources + state encoding.
		// Flax GI (FGI-030): Global Surface Atlas textures and buffers.
		// Flax GI (FGI-031/032): tile rasterization and clear pass.
		// Flax DDGI cascade descriptors (CPU-computed each frame).
		// Flax GI (FGI-056): per-cascade update scheduling
		static constexpr uint32_t kFlaxCascadeUpdateFrequencies[4] = {2, 3, 5, 7};
		[[nodiscard]] glm::vec3 computeFlaxCoverageCenter(const glm::vec3& cameraPosition) const;
		void rebuildFlaxRadianceSources();
		void updateFlaxCascadeScheduling(const glm::vec3& cameraPos);
		// DDGI (Wave D3-2): probe visualization debug draw. Resources are only
		// created for the current DDGI path; the draw additionally
		// requires the ImGui "DDGI Probe Visualize" checkbox (default false).
	};

	class OverlayInteraction : public FrameTypes
	{
	public:
		SceneTransfers& m_assets;
		FrameState& m_data;
		SceneUpdates& m_peerScene;

		OverlayInteraction(SceneTransfers& assets,
			FrameState& data,
			SceneUpdates& peerScene) noexcept
			: m_assets(assets),
			  m_data(data),
			  m_peerScene(peerScene) {}
		~OverlayInteraction();

		void beginUiFrame() { m_imguiHost.beginFrame(); }
		void prepareUi(const RenderParams& params) const;
		ScreenOverlay::TextureID registerDebugTexture(rhi::TextureViewHandle view)
		{
			return m_imguiHost.registerDebugTexture(view);
		}
		void unregisterDebugTexture(ScreenOverlay::TextureID textureId)
		{
			m_imguiHost.unregisterDebugTexture(textureId);
		}

		TextureHandle getViewportTextureHandle() const { return m_assets.getViewportTextureHandle(); }
		uint64_t getViewportTextureID(TextureHandle handle);
		ImGuiOverlayHost m_imguiHost;
	};

	class VisibilitySetup : public FrameTypes
	{
	public:
		GeometryFeature& m_geometryFeature;
		ShadowFeature& m_shadowFeature;
		DebugDrawFeature& m_debugDrawFeature;
		VisibilitySortFeature& m_sort;
		FrameSubmission& m_submission;
		RasterDeviceState& m_deviceState;
		CullingStreams& m_streams;
		GPUScene& m_scene;
		FrameState& m_data;

		VisibilitySetup(GeometryFeature& geometryFeature,
			ShadowFeature& shadowFeature,
			DebugDrawFeature& debugDrawFeature,
			VisibilitySortFeature& sort,
			FrameSubmission& submission,
			RasterDeviceState& deviceState,
			CullingStreams& streams,
			GPUScene& scene,
			FrameState& data) noexcept
			: m_geometryFeature(geometryFeature),
			  m_shadowFeature(shadowFeature),
			  m_debugDrawFeature(debugDrawFeature),
			  m_sort(sort),
			  m_submission(submission),
			  m_deviceState(deviceState),
			  m_streams(streams),
			  m_scene(scene),
			  m_data(data) {}

		[[nodiscard]] const shaderio::GPUCullStats& getLastGPUCullingStats() const
		{
			return m_streams.getLastGPUCullingStats();
		}

		[[nodiscard]] bool isGPUCullingStatsValid() const { return m_streams.isGPUCullingStatsValid(); }

		// Capture only, after the measured window and before another frame can reuse its slot.

		[[nodiscard]] uint32_t getPreviousGPUCullingObjectCount(uint32_t frameIndex) const
		{
			return m_streams.getPreviousGPUCullingObjectCount(frameIndex, nullptr);
		}

		[[nodiscard]] uint32_t getSafePersistentObjectCount() const;

		void setShadowAtlasAllocatedTiles(uint32_t tiles) { m_shadowFeature.shadowAtlasAllocatedTiles = tiles; }

		[[nodiscard]] shaderio::ShadowCullPushConstants buildShadowCullPushConstants(uint32_t cascadeIndex,
			uint32_t objectCount) const;

		[[nodiscard]] rhi::BufferHandle getPreviousPersistentIndirectStreamBufferRHIHandle(
			uint32_t frameIndex) const
		{
			return m_streams.getPersistentIndirectStreamBufferRHIHandle(getPreviousFrameIndex(frameIndex));
		}

		void invalidateSortedBootstrapStateForFrame(uint32_t frameIndex) { invalidateSortedBootstrapState(frameIndex); }

		void publishSortedBootstrapStateForFrame(uint32_t frameIndex, uint32_t opaqueCapacity, uint32_t alphaCapacity)
		{
			recordSortedBootstrapState(frameIndex, opaqueCapacity, alphaCapacity);
		}
		void publishRawCullingBootstrapStateForFrame(uint32_t frameIndex, uint32_t objectCount)
		{
			recordRawCullingBootstrapState(frameIndex, objectCount);
		}

		void recordDepthPrepassVisibilitySource(bool usedPreviousFrameIndirect,
		                                        bool usedSortedBootstrap,
		                                        uint32_t previousObjectCount,
		                                        uint32_t opaqueMaxDrawCount,
		                                        uint32_t alphaMaxDrawCount);
		void recordGBufferRawVisibilitySource(bool usedRawCullingStream, uint32_t objectCount);
		void recordForwardVisibilityPatch(bool patched, uint32_t transparentCapacity, uint32_t totalPersistentCapacity);
		void uploadSharedMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData)
		{
			m_streams.uploadMDIDrawData(frameIndex, drawData);
		}

		void uploadDepthMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData)
		{
			m_streams.uploadDepthMDIDrawData(frameIndex, drawData);
		}

		void uploadGBufferMDIDrawData(uint32_t frameIndex, std::span<const shaderio::DrawUniforms> drawData)
		{
			m_streams.uploadGBufferMDIDrawData(frameIndex, drawData);
		}

		void ensurePersistentIndirectStream(uint32_t frameIndex, uint32_t requiredDrawCount)
		{
			m_streams.ensurePersistentIndirectStream(frameIndex, requiredDrawCount);
		}

		bool prepareAndDispatchVisibilityPatch(rhi::CommandBuffer& cmdBuffer,
		                                       uint32_t frameIndex,
			                                       rhi::BufferHandle targetIndirectBuffer,
			                                       uint32_t categoryValue,
			                                       uint32_t outputOffset,
			                                       uint32_t outputCapacity);

		void prepareVisibilitySortInputs(uint32_t frameIndex);
		void updateTransparentVisibilityPatchArgumentTable(uint32_t frameIndex,
		                                                   rhi::BufferHandle sortKeyBuffer,
		                                                   rhi::BufferHandle sortValueBuffer,
		                                                   rhi::BufferHandle sourceIndirectBuffer,
		                                                   rhi::BufferHandle targetIndirectBuffer);
		[[nodiscard]] uint32_t getPreviousFrameIndex(uint32_t frameIndex) const;
		void invalidateSortedBootstrapStates();
		void invalidateSortedBootstrapState(uint32_t frameIndex);
		void recordSortedBootstrapState(uint32_t frameIndex, uint32_t opaqueCapacity, uint32_t alphaCapacity);
		void invalidateRawCullingBootstrapStates();
		void invalidateRawCullingBootstrapState(uint32_t frameIndex);
		void recordRawCullingBootstrapState(uint32_t frameIndex, uint32_t objectCount);
		VisibilityFrameData m_visibilityFrame{};
		// A301/A317: renderer-owned visibility module state (bootstrap ring + publication tracking).

		void publishVisibilityFrame(uint32_t frameIndex);
		RenderVisibilityInputs m_visibilityInputs{};
	};

	// Ephemeral borrows used after submission. Diagnostics cannot record or submit work.
	struct FrameDiagnostics final
	{
		SurfaceFeature& m_surfaceFeature;
		ShadowFeature& m_shadowFeature;
		LightingFeature& m_lightingFeature;
		ScreenSpaceFeature& m_screenSpaceFeature;
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;
		SceneTargetAccess& m_sceneTargets;
		CullingStreams& m_streams;
		TemporalBindings& m_temporal;
		FrameState& m_data;
		LightingSetup& m_peerLighting;
		VisibilitySetup& m_peerVisibility;
		void publish(uint32_t frameIndex, uint32_t safeObjectCount, const RenderParams& gpuParams);
	};

	class FramePreparation : public FrameTypes
	{
	public:
		GeometryFeature& m_geometryFeature;
		SurfaceFeature& m_surfaceFeature;
		ShadowFeature& m_shadowFeature;
		LightingFeature& m_lightingFeature;
		ScreenSpaceFeature& m_screenSpaceFeature;
		FramePolicy& m_policy;
		ReconstructionFeature& m_reconstructionFeature;
		PostProcessFeature& m_postProcessFeature;
		VisibilitySortFeature& m_sort;
		FrameSubmission& m_submission;
		RasterDeviceState& m_deviceState;
		SceneTargetAccess& m_sceneTargets;
		CullingStreams& m_streams;
		LightUniforms& m_uniforms;
		RasterTables& m_tables;
		SceneTransfers& m_assets;
		TemporalBindings& m_temporal;
		GPUScene& m_scene;
		PassGenerations& m_plans;
		FrameState& m_data;
		SceneUpdates& m_peerScene;
		LightingSetup& m_peerLighting;
		IndirectLighting& m_peerGi;
		OverlayInteraction& m_peerUi;
		VisibilitySetup& m_peerVisibility;

		FramePreparation(GeometryFeature& geometryFeature,
			SurfaceFeature& surfaceFeature,
			ShadowFeature& shadowFeature,
			LightingFeature& lightingFeature,
			ScreenSpaceFeature& screenSpaceFeature,
			FramePolicy& policy,
			ReconstructionFeature& reconstructionFeature,
			PostProcessFeature& postProcessFeature,
			VisibilitySortFeature& sort,
			FrameSubmission& submission,
			RasterDeviceState& deviceState,
			SceneTargetAccess& sceneTargets,
			CullingStreams& streams,
			LightUniforms& uniforms,
			RasterTables& tables,
			SceneTransfers& assets,
			TemporalBindings& temporal,
			GPUScene& scene,
			PassGenerations& plans,
			FrameState& data,
			SceneUpdates& peerScene,
			LightingSetup& peerLighting,
			IndirectLighting& peerGi,
			OverlayInteraction& peerUi,
			VisibilitySetup& peerVisibility) noexcept
			: m_geometryFeature(geometryFeature),
			  m_surfaceFeature(surfaceFeature),
			  m_shadowFeature(shadowFeature),
			  m_lightingFeature(lightingFeature),
			  m_screenSpaceFeature(screenSpaceFeature),
			  m_policy(policy),
			  m_reconstructionFeature(reconstructionFeature),
			  m_postProcessFeature(postProcessFeature),
			  m_sort(sort),
			  m_submission(submission),
			  m_deviceState(deviceState),
			  m_sceneTargets(sceneTargets),
			  m_streams(streams),
			  m_uniforms(uniforms),
			  m_tables(tables),
			  m_assets(assets),
			  m_temporal(temporal),
			  m_scene(scene),
			  m_plans(plans),
			  m_data(data),
			  m_peerScene(peerScene),
			  m_peerLighting(peerLighting),
			  m_peerGi(peerGi),
			  m_peerUi(peerUi),
			  m_peerVisibility(peerVisibility) {}

		[[nodiscard]] const char* rasterFallbackReason(const RendererSupport& support) const;
		[[nodiscard]] bool usesHybridGraph() const noexcept { return m_data.m_useHybridGraph; }
		// True when the frame was submitted, regardless of presentation status.
		bool render(PipelineLifecycle& life, const RenderParams& params, const DebugPassOptions* options = nullptr, struct RenderOutput* output = nullptr);

		[[nodiscard]] const RendererRuntimeStats& getRuntimeStats() const { return m_data.m_runtimeStats; }
		void setMetalFxHistoryValid(bool valid) { m_reconstructionFeature.history.frame.metalFxWritten = valid; }

		void markTAAResolveHistoryWrittenThisFrame();

		[[nodiscard]] RuntimeProfileSnapshot getRuntimeProfileSnapshot() const { return profiler().snapshot(); }
		[[nodiscard]] ScreenPassTargets getScreenColorDepthTargets() const
		{
			ScreenPassTargets targets{};
			const bool ready = !m_data.m_frameTargets.surface.sceneColorHdrImage.isNull() && !m_data.m_frameTargets.surface.sceneColorHdrView.isNull()
				&& !m_data.m_frameTargets.surface.sceneDepthImage.isNull() && !m_data.m_frameTargets.surface.sceneDepthView.isNull()
				&& m_data.m_frameTargets.surface.sceneDepthExtent.width != 0u && m_data.m_frameTargets.surface.sceneDepthExtent.height != 0u;
			if (!ready)
			{
				return targets;
			}
			targets.colorView = m_data.m_frameTargets.surface.sceneColorHdrView;
			targets.depthView = m_data.m_frameTargets.surface.sceneDepthView;
			targets.depthAspect = depthAspectForFormat(m_data.m_frameTargets.surface.sceneDepthFormat);
			targets.extent = {m_data.m_frameTargets.surface.sceneDepthExtent.width, m_data.m_frameTargets.surface.sceneDepthExtent.height};
			targets.valid = true;
			return targets;
		}

		[[nodiscard]] static rhi::TextureAspect depthAspectForFormat(rhi::TextureFormat format)
		{
			switch (format)
			{
			case rhi::TextureFormat::d24UnormS8:
			case rhi::TextureFormat::d32SfloatS8:
				return rhi::TextureAspect::depthStencil;
			default:
				return rhi::TextureAspect::depth;
			}
		}

		void bindStaticPassResources(PassExecutor& graph);


		void prepareFrameSlot(PipelineLifecycle& life, const FrameContext& frame, const RenderParams& params, RenderParams& gpuParams, bool visibilitySortEnabled, FramePublication& publication);
		void commitFrame(const RenderParams& params, const RenderParams& gpuParams, RenderOutput* output, uint32_t safeObjectCount, FrameHistory::Attempt& historyAttempt, FramePublication& publication);

		[[nodiscard]] bool submitPassGraph(
			const RenderParams& params,

			const FrameSlotReadyCallback& onFrameSlotReady);

		[[nodiscard]] bool executePassGraph(
			const RenderParams& params,
			const FrameSlotReadyCallback& onFrameSlotReady);
		void recordPassGraph(const FrameContext& frame, const RenderParams& params);
		void resetTemporalAndPersistentTextureStates();
		void updateOwnershipDiagnostics(uint32_t frameIndex, uint32_t safeObjectCount);
		void syncDepthPrepassBindings(uint32_t frameIndex);
		void syncGBufferPassBindings(uint32_t frameIndex);
		void syncCSMShadowPassBindings(uint32_t frameIndex);
		void syncShadowAtlasPassBindings(uint32_t frameIndex);
		void syncForwardPassBindings(uint32_t frameIndex);
		void refreshPassBindings(uint32_t frameIndex);


		PassExecutor& executor() const { return m_plans.graph(); }
		PassProfiler& profiler() const { return m_plans.profiler(); }
		// Hybrid RT per-frame schedule (feature 001-hybrid-rt-gi, T022). Computed once per frame;
		// it is the only place that decides which ray-traced features run.
		// Feature 002: built by the app (the single owner of CLI/settings) and published into the pass
		// context each frame, exactly like m_policy.rtSchedule.
		// A314: binding environment for the frame being recorded, published into the pass context.
		// Filled once per render() call from the frame-local argument tables and extents.
		PassBindings m_passBindings{};
		// A301: visibility module inputs for the frame being recorded.

		// Feature 002: the app owns CLI/settings and builds the schedule once per settings change; the
		// renderer only stores it and republishes it into the pass context each frame.
		// A301: publish the visibility module inputs once the scene view for the frame is refreshed.

		// Unified previous-frame surface history (PrevDepth + PrevNormal) shared by
		// all spatiotemporal denoisers and multi-bounce reprojection.
		// Step 6 unified indirect (T027).
		// White-furnace test resources (only created when MGIP_RTGI_FURNACE=1).
		// Per-frame-slot cache for the SSR argument table. Rebuilt only when a binding source
		// changes; owned by the screen-space module. Frame-local tables are
		// destroyed at the start of every frame.
	};

	inline void SceneUpdates::executeUploadCommand(std::function<void(rhi::CommandBuffer&)> uploadFn)
	{
		m_scene.submitUpload([&] { m_submission.executeUploadCommand(std::move(uploadFn)); }, m_data.m_runtimeStats);
	}
	inline IndirectLightingLifecycle PipelineLifecycle::indirectLightingLifecycle()
	{
		return {m_submission, m_sceneTargets, m_screenSpaceFeature, m_reconstructionFeature, m_rays ? &m_rays->passes : nullptr, m_policy,
		        m_radianceCacheFeature, m_shadowFeature, m_data.m_targets, m_furnace, m_data.m_useHybridGraph};
	}
	inline uint32_t IndirectLighting::getActivePTDebugSignalMask() const
	{
		uint32_t mask = 0u;
		if (m_rtReference && !m_rtReference->m_introReferenceTarget.view().isNull() && m_reconstructionFeature.history.frame.reference.accumulatedSamples > 0u)
		{
			mask |= 32u;
		}
		// Local analytic light diagnostics (DebugView modes 21..23, T008/FR-003). Set before the
		// Reference early-out because Reference mode samples the same light list.
		if (m_peerLighting.getActivePointLightCount() + m_lightingFeature.lightResources.getActiveSpotLightCount() > 0u)
		{
			mask |= 128u;
		}
		if (m_policy.introSchedule.mode == IntroMode::Reference)
		{
			return mask;
		}
		if (isRTGIEnabled())
		{
			mask |= 1u;
			if (getDDGIConfig().rtgiReflectionsEnabled && !m_reconstructionFeature.targets.rtReflectionResolvedView.isNull())
			{
				mask |= 2u;
			}
		}
		if (isHybridRTDirectLightingActive())
		{
			mask |= 4u;
		}
		if (isSHaRCActive() && m_radianceCacheFeature.sharcRenderer.isReady())
		{
			mask |= 8u;
			if (m_rays && m_policy.introSchedule.runs(IntroPass::UnifiedIndirect) && !m_rays->passes.introIndirectPipeline.isNull()
				&& !m_policy.targets.rtReflectionRawView.isNull() && m_policy.hybridTelemetry.isReady())
				mask |= 256u;
		}
		if (isRTAOActive())
		{
			mask |= 16u;
		}
		return mask;
	}
	inline bool IndirectLighting::needsRayTracingScene() const
	{
        if(m_policy.externalRayLighting) return true;
		if (!m_data.m_useHybridGraph) return false;
		if (isRTGIFurnaceEnabled())
		{
			return true;
		}
		// Feature 002: Reference mode traces its own paths, so it needs the scene acceleration
		// structure even though every realtime substitute is suppressed (suppressed=0x1F). Without
		// this the reference pass had no TLAS to trace against and silently never dispatched.
		if (m_policy.introSchedule.mode == IntroMode::Reference)
		{
			return true;
		}
		const DDGIConfig& cfg = getDDGIConfig();
		return cfg.rtgiEnabled || cfg.hybridRTDirectLightingEnabled
			|| cfg.rtaoEnabled || cfg.flaxGIHardwareRayTracing;
	}
	inline void OverlayInteraction::prepareUi(const RenderParams& params) const{ m_data.presentation.overlay->prepareUi(params); }
	inline uint64_t OverlayInteraction::getViewportTextureID(TextureHandle handle)
	{
		const RasterTypes::ViewportTextureRef ref = m_assets.resolveViewportTexture(handle);
		switch (ref.kind)
		{
		case RasterTypes::ViewportTextureRef::Kind::viewportAttachment:
			return static_cast<uint64_t>(m_peerScene.m_sceneResources.requestAttachmentTextureID(ref.attachmentIndex));
		case RasterTypes::ViewportTextureRef::Kind::outputTexture:
			return static_cast<uint64_t>(m_peerScene.m_sceneResources.getOutputTextureImID());
		case RasterTypes::ViewportTextureRef::Kind::none:
		default:
			return uint64_t{};
		}
	}
	inline bool FramePreparation::submitPassGraph(
			const RenderParams& params,

			const FrameSlotReadyCallback& onFrameSlotReady)
	{
		try
		{
			return executePassGraph(params, onFrameSlotReady);
		}
		catch (...)
		{
			const auto execution = executor().execution();
			if (execution.status == PassExecutor::Status::recorded)
				executor().abandonRecording();
			throw;
		}
	}

} // namespace demo
