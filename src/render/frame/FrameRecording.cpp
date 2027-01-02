#include "../renderer/IRenderer.h"
#include "FrameOperations.h"
#include "../gpu_scene/SceneUploadMath.h"
#include "../../loader/GltfLoader.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/ArgumentTables.h"
#include "../view/ClipSpaceConvention.h"
#include "../resources/UploadUtils.h"
#include "../gpu_scene/SceneUploadPlan.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include "FrameTuning.h"
#include "../graph/FrameExecutor.h"
#include <bit>

namespace demo
{
	using namespace frame_detail;
	namespace
	{
		float halton(uint64_t index, uint32_t base)
		{
			float result = 0.0f;
			float fraction = 1.0f / static_cast<float>(base);
			while (index > 0)
			{
				result += static_cast<float>(index % base) * fraction;
				index /= base;
				fraction /= static_cast<float>(base);
			}
			return result;
		}

		uint32_t computeBitonicSortPassCount(uint32_t visibleCount)
		{
			uint32_t passes = 0;
			for (uint32_t width = 2; width <= std::max(visibleCount, 1u); width <<= 1u)
			{
				for (uint32_t stride = width >> 1u; stride > 0; stride >>= 1u)
				{
					++passes;
				}
			}
			return passes;
		}

		uint32_t encodeSortableFloatKey(float value)
		{
			uint32_t bits = 0u;
			static_assert(sizeof(bits) == sizeof(value));
			std::memcpy(&bits, &value, sizeof(bits));
			return bits;
		}

		uint32_t encodeVisibilitySortKey(uint32_t categoryValue, uint32_t subKey)
		{
			return categoryValue | (subKey & kVisibilitySortKeyMask);
		}





	}

	bool FramePreparation::executePassGraph(
		const RenderParams& params,
		const FrameSlotReadyCallback& onFrameSlotReady)
	{
		VKDEMO_CPU_SCOPE("Renderer.ExecutePassGraph");
		m_plans.collect([this](rhi::SubmissionToken token) {
			auto& queue = m_submission.m_runtime.frameScheduler.queue();
			return token.queue == queue.identity() && queue.isComplete(token);
		});
		FrameExecutor execution{executor(), profiler()};
		m_submission.syncViewportSize(params.viewportSize);
		return execution.execute(m_submission, onFrameSlotReady, [&](const FrameContext& frame) {
			if (m_deviceState.getCurrentFrameIndexHint() != frame.frameIndex)
				throw std::logic_error("Frame-slot callback advanced the frame ring");
			m_streams.cacheGPUCullingStats(frame, params.debugOptions.showGPUCullingOverlay);
		}, [&](const FrameContext& frame) { recordPassGraph(frame, params); });
	}

	void IndirectLighting::prepareProbeFrame(const RenderParams& params)
	{
		if (params.cameraUniforms && isFlaxStyleDDGIRequested())
			updateFlaxCascadeScheduling(params.cameraUniforms->cameraPosition);
	}

	void IndirectLighting::prepareLightingFrame()
	{
		updateRTSchedule();
		if (!m_rays || m_policy.externalRayLighting) return;
		if (m_policy.introSchedule.mode != IntroMode::Reference) (void)ensureSHaRCResources();
		m_policy.hybridTelemetry.collect(m_submission.getRHIDevice(), m_submission.getFrameNumber(),
		                                 m_submission.getFrameRingDepth());
	}

	void IndirectLighting::publishDirectInputs(uint32_t currentFrameIndex)
	{
		if (!m_rays || m_policy.introSchedule.mode == IntroMode::Reference) return;
		m_rays->passes.directInputs = DirectLightingInputs{
			.direct = isHybridRTDirectLightingActive(),
			.ao = isRTAOActive(),
			.acceleration = &getASManager(),
			.geometry = &m_rays->scene.geometryMaterialDB,
			.config = &getDDGIConfig(),
			.temporalFrame = m_reconstructionFeature.history.frame.temporalFrameCounter,
			.pointCount = static_cast<uint32_t>(m_peerLighting.getActivePointLightCount()),
			.spotCount = static_cast<uint32_t>(m_lightingFeature.lightResources.getActiveSpotLightCount()),
			.emissiveCount = static_cast<uint32_t>(m_peerLighting.getEmissiveLightCount()),
			.device = &m_submission,
			.sampler = m_data.m_linearRepeatSamplerHandle,
			.surface = &getTemporalSurfaceHistory(),
			.reconstruction = &getSignalReconstruction(),
			.instances = getRTGIInstanceBuffer(),
			.vertices = getRTGeometryVertexArena(),
			.indices = getRTGeometryIndexArena(),
			.points = m_peerLighting.getRTGIPointLightBuffer(currentFrameIndex),
			.spots = m_peerLighting.getRTGISpotLightBuffer(currentFrameIndex),
			.emissive = m_peerLighting.getEmissiveLightBuffer(),
		};
	}

	void FramePreparation::recordPassGraph(const FrameContext& frame, const RenderParams& params)
	{
		VKDEMO_CPU_SCOPE("Renderer.RecordPassGraph");
		ASSERT(frame.isValid(), "FramePreparation::recordPassGraph requires a valid FrameContext");
		const uint32_t currentFrameIndex = frame.frameIndex;
		const auto* activeScene = params.visibilityInputs == &m_peerVisibility.m_visibilityInputs ? &m_data.m_sceneView : nullptr;
		const PreparedFrameRecording prepared =
			m_submission.prepareFrameRecording(frame, params, activeScene);

		const FrameExecutor execution{executor(), profiler()};
		executor().bindBuffer({
			.handle = kTransientAllocatorBufferHandle,
			.rhiBuffer = prepared.transientAllocator->getBufferHandle(),
		});
		execution.bindFrameBuffers(m_lightingFeature.frameBuffers(currentFrameIndex));
		executor().bindBuffer({
			.handle = kPassGPUCullObjectBufferHandle,
			.rhiBuffer = prepared.gpuCullObjectBuffer,
		});
		executor().bindBuffer({
			.handle = kPassGPUCullDrawCountHandle,
			.rhiBuffer = m_streams.getGPUCullingDrawCountBufferRHIHandle(currentFrameIndex),
		});
		executor().bindBuffer({
			.handle = kPassGPUCullIndirectBufferHandle,
			.rhiBuffer = prepared.gpuCullIndirectBuffer,
		});
		executor().bindBuffer({
			.handle = kPassGPUCullStatsBufferHandle,
			.rhiBuffer = prepared.gpuCullStatsBuffer,
		});
		executor().bindBuffer({
			.handle = kPassGPUCullUniformBufferHandle,
			.rhiBuffer = prepared.gpuCullUniformBuffer,
		});
		executor().bindBuffer({
			.handle = kPassGPUCullResultBufferHandle,
			.rhiBuffer = prepared.gpuCullResultBuffer,
		});
		const uint64_t frameNumber = m_submission.getFrameNumber();
#ifdef MGIP_FRAME_TRACE
      if (frameNumber % 300 == 0)
      {
        const auto snapshot = profiler().snapshot();
        // Sample only a retired frame with a known identity, before a new submission
        // can replace its staging contents. This does not wait for the previous slot.
        if (snapshot.identity.slot == currentFrameIndex && snapshot.identity.submission.isValid()
            && frame.queue->isComplete(snapshot.identity.submission))
        {
          const auto staging = m_streams.getGPUCullingStatsStagingHandle(currentFrameIndex);
          auto& device = m_submission.getRHIDevice();
          if (!staging.isNull() && device.invalidateMappedBufferRange(staging, 0, sizeof(shaderio::GPUCullStats)))
          {
            if (auto* mapped = device.mapBuffer(staging))
            {
              shaderio::GPUCullStats c{};
              std::memcpy(&c, mapped, sizeof(c));
              if (c.totalCount <= m_streams.getGPUCullingObjectCount(currentFrameIndex) && c.visibleCount <= c.totalCount)
#ifdef MGIP_GPU_SKINNING
                LOGI("[FrameTrace] profile=%llu cull total=%u visible=%u frustum=%u occlusion=%u actors=%u actor_visible=%u",
#else
                LOGI("[FrameTrace] profile=%llu cull total=%u visible=%u frustum=%u occlusion=%u lod=%u saved_indices=%u",
#endif
                     static_cast<unsigned long long>(snapshot.identity.frameNumber), c.totalCount, c.visibleCount,
                     c.frustumCulledCount, c.occlusionCulledCount, c._padding1, c._padding2);
            }
          }
        }
        for (size_t i = 0; i < snapshot.passNames.size(); ++i)
        {
          const double gpu = snapshot.gpuValid && snapshot.gpuPassAvailable[i]
              ? snapshot.gpuPassDurationsMs[i] : -1.0;
          if (gpu > 0.0 || snapshot.cpuPassDurationsMs[i] > 0.0)
            LOGI("[FrameTrace] profile=%llu pass=%s cpu_ms=%.4f gpu_ms=%.4f",
                 static_cast<unsigned long long>(snapshot.identity.frameNumber),
                 snapshot.passNames[i].c_str(), snapshot.cpuPassDurationsMs[i], gpu);
        }
      }
#endif
		// Refresh per-frame pass bindings after slot preparation / resize / scene refresh.
		refreshPassBindings(currentFrameIndex);
		PassRecordingStats recordingStats{.slot = currentFrameIndex, .frameNumber = frameNumber};
		m_submission.resetRecordingStats(currentFrameIndex, frameNumber);
		const PassNode* acquireBefore = m_data.presentation.present.get();
		bool directPresent = false;
#ifdef MGIP_DIRECT_PRESENT
		if (auto* final = m_postProcessFeature.finalColorPass.get())
		{
			const auto* presentation = m_submission.getPresentation();
			const bool eligible = params.presentOnly && !params.renderUi && !params.debugOptions.frameGeneration &&
				presentation && presentation->swapchain &&
				presentation->swapchain->getFormat() == m_postProcessFeature.directColorFormat &&
				acquireBefore && executor().isPassEnabled(*acquireBefore) && executor().isPassEnabled(*final) &&
				!m_passBindings.lightingSceneArgumentTable.isNull();
			directPresent = final->selectPresentation(eligible ? presentation->swapchain->getExtent() : rhi::Extent2D{},
				m_postProcessFeature.directColorPipeline);
			if (directPresent) acquireBefore = final;
		}
#endif
		const PassFrameData passFrame{
			.cameraUniforms = params.cameraUniforms,
			.lightSettings = params.lightSettings,
			.sceneLights = params.sceneLights,
			.debugOptions = params.debugOptions,
			.automationDebugMarker = params.automationDebugMarker,
			.visibilityInputs = params.visibilityInputs,
			.frameTargets = params.frameTargets,
			.meshCount = params.gltfModel ? static_cast<uint32_t>(params.gltfModel->meshes.size()) : 0u,
			.timeSeconds = params.timeSeconds,
			.renderUi = params.renderUi,
#ifdef MGIP_DIRECT_PRESENT
			.directPresent = directPresent,
#endif
			.deltaTime = params.deltaTime,
#if defined(MGIP_TILE_DEFERRED) && defined(MGIP_RASTER_LOD)
            .grassPatches = params.grassPatches,
#ifdef MGIP_FIXED_WORLD_MDI
            .fixedWorldMDI = activeScene && params.noCardTips && !params.grassPatches.empty() &&
                             !m_peerScene.isMeshletRenderingActive() && m_peerScene.hasFixedModels(currentFrameIndex),
#endif
#endif
		};
		const demo::PassContext context{
			.transientAllocator = prepared.transientAllocator,
			.frameIndex = currentFrameIndex,
			.frameNumber = frameNumber,
			.passIndex = 0u,
			.params = &passFrame,
			.cameraAlloc = prepared.cameraAlloc,
			.cameraAllocValid = true,
			.commandBuffer = frame.commandBuffer,
			// A314: the frame owner publishes its binding environment once per frame.
			.passBindings = &m_passBindings,
			.recordingStats = &recordingStats,
		};
		m_peerGi.publishDirectInputs(currentFrameIndex);
		profiler().resetSlot(frame);

		{
			// Views borrow the current scene and host packet only during synchronous recording.
			struct ReleaseInputs
			{
				FramePreparation& owner;
				~ReleaseInputs()
				{
					owner.m_shadowFeature.bindCasters({});
					if (owner.m_data.presentation.overlay) owner.m_data.presentation.overlay->bindOverlay(nullptr);
				}
			} release{*this};
			if (m_data.presentation.overlay) m_data.presentation.overlay->bindOverlay(&params);
			ShadowCasterInputs casters{};
			if (const auto* scene = activeScene;
			    scene && params.visibilityInputs && params.visibilityInputs->usePersistentCullingObjects)
			{
				if (scene->shadowPackedMeshes)
					casters.meshes = {scene->shadowPackedMeshes, scene->shadowPackedMeshCount};
				casters.vertices = scene->shadowPackedVertexBuffer;
				casters.indices = scene->shadowPackedIndexBuffer;
				casters.contentVersion = scene->shadowContentVersion;
			}
			m_shadowFeature.bindCasters(casters);
			execution.record(context, *frame.queue, acquireBefore, [this, directPresent] {
				if (!m_submission.acquireSwapchainImageForPresent(directPresent)) return;
#ifdef MGIP_DIRECT_PRESENT
				if (directPresent)
				{
					const auto& presentation = *m_submission.getPresentation();
					auto image = presentation.swapchain->currentTexture();
					auto view = presentation.swapchain->textureView(presentation.currentImageIndex);
					if (image.isNull() || view.isNull()) throw std::logic_error("Invalid acquired color target");
					m_postProcessFeature.finalColorPass->bindAcquiredColor(image, view, presentation.swapchain->getPresentRotation());
				}
#endif
			});
		}

		m_submission.setRecordingStats(recordingStats.slot,
		                             recordingStats.frameNumber,
		                             recordingStats.cullInputs,
		                             recordingStats.gbufferDirectDraws,
		                             recordingStats.gbufferIndirectLimit);

	}

	bool FramePreparation::render(PipelineLifecycle& life, const RenderParams& params, const DebugPassOptions* options, RenderOutput* output)
	{
        if (params.renderUi && !m_peerUi.m_imguiHost.isInitialized())
            throw std::logic_error("UI requested without a screen overlay");
		VKDEMO_CPU_SCOPE("Renderer.Render");
		// A314/A316: publish the frame's binding environment once, so passes stop reading the
		// argument tables/extents back off this renderer through per-feature getters.
		refreshPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_peerScene.applyMaterialPreview(params.materialPreview);
		// Record the render scale and consume it through the full life.resize() path (which
		// rebuilds scene targets AND refreshes HiZ / pass bindings), never mid-recording.
		const float requestedRenderScale = std::clamp(options ? options->renderScale : params.debugOptions.renderScale, 0.1f, 1.0f);
		const bool renderScaleChanged =
			requestedRenderScale != m_peerScene.m_sceneResources.getRenderScale();
		m_sceneTargets.setSceneRenderScale(requestedRenderScale);
		// PipelineLifecycle resizes feature targets before refreshing scene handles or
		// preparing temporal state. Viewport resize compares against the DISPLAY extent
		// (window size), not the render extent, which is scaled by renderScale.
		const rhi::Extent2D currentDisplayExtent = m_sceneTargets.getDisplayExtent();
		if (renderScaleChanged)
		{
			life.resize(currentDisplayExtent);
		}
		else if (params.viewportSize.width > 0u && params.viewportSize.height > 0u
			&& (params.viewportSize.width != currentDisplayExtent.width
				|| params.viewportSize.height != currentDisplayExtent.height))
		{
			life.resize(params.viewportSize);
		}
		const bool sceneRenderingSuspended = m_peerScene.m_suspendSceneRendering;
		if (params.cameraCutSerial != m_reconstructionFeature.history.frame.cameraCutSerial)
		{
			m_reconstructionFeature.history.invalidateContent();
			m_reconstructionFeature.history.frame.cameraCutSerial = params.cameraCutSerial;
		}
		if (!sceneRenderingSuspended) m_peerGi.ensureRayTracingScene();
		FrameHistory::Attempt historyAttempt(m_reconstructionFeature.history);
		{
			m_surfaceFeature.hiZDepthPyramid.resize(m_sceneTargets.getSceneExtent());
		}
		{
			m_peerScene.flushPendingMeshletUpload();
		}
		{
			m_peerScene.flushPendingSceneUploads();
		}
		{
					const rhi::TextureHandle sceneOutputBeforeRefresh =
						m_data.m_frameTargets.surface.outputImage;
					const rhi::TextureHandle sceneDepthBeforeRefresh =
						m_data.m_frameTargets.surface.sceneDepthImage;
					m_peerScene.refreshSceneView();
					if (sceneOutputBeforeRefresh != m_data.m_frameTargets.surface.outputImage ||
						sceneDepthBeforeRefresh != m_data.m_frameTargets.surface.sceneDepthImage)
					{
						// FrameSubmission may rebuild swapchain-dependent images inside
						// renderWithPassExecutor after PipelineLifecycle::resize returned.
					}
		}
		const uint32_t safeObjectCount = m_peerVisibility.getSafePersistentObjectCount();
		const shaderio::GPUCullDrawCounts cachedDrawCounts = m_streams.getLastGPUCullingDrawCounts();
		const uint32_t visibleCount = cachedDrawCounts.totalCount;
		m_data.m_runtimeStats.batchStats.visibleCount = visibleCount;
		m_data.m_runtimeStats.batchStats.batchCount =
			static_cast<uint32_t>((cachedDrawCounts.opaqueCount > 0u ? 1u : 0u)
				+ (cachedDrawCounts.alphaTestCount > 0u ? 1u : 0u)
				+ (cachedDrawCounts.transparentCount > 0u ? 1u : 0u));
		m_data.m_runtimeStats.batchStats.sortPassCount = 0u;
		const std::span<const uint32_t> opaqueDrawIndices = m_peerScene.getOpaqueDrawIndices();
		const std::span<const uint32_t> alphaTestDrawIndices = m_peerScene.getAlphaTestDrawIndices();
		const std::span<const uint32_t> transparentDrawIndices = m_peerScene.getTransparentDrawIndices();
		// history ping-pong 视图在 frame-slot-ready callback 中 refreshSceneView
		// 之后、lighting descriptor update 之前选择，确保 FrameSubmission 内部的
		// resize/rebuild 不会留下 stale views。
		// TAA 奇偶性由 m_reconstructionFeature.history.frame.taaHistoryWriteIndex 独立维护，并且只在真正写 history 后推进；
		// 全局 m_reconstructionFeature.history.frame.temporalFrameCounter 继续服务 jitter/DDGI。飞行帧 ring index 不能代替
		// 任何时间奇偶性，否则交换链 ≥3 镜像时会周期性读到旧历史。
		bool csmCascadeMatricesPrepared = params.csmCascadeMatricesPrepared;
		if (shouldUpdateCSMCascadeMatrices(params))
		{
			// This pre-wait call prepares the CPU cascade snapshot. GPU-driven per-frame
			// lighting data is copied only by the slot-ready callback below; the legacy
			// single CSM UBO mirror is not used as a frame-slot synchronization mechanism.
			m_peerLighting.updateCSMShadowMatrices(params);
			csmCascadeMatricesPrepared = true;
		}
		m_data.m_runtimeStats.visibilityOwnership = VisibilityOwnership::gpuOwned;
		m_data.m_runtimeStats.visibilityDiagnostics = FrameVisibilityDiagnostics{
			.safeObjectCount = safeObjectCount,
			.currentGPUCullingObjectCount = 0u,
			.previousGPUCullingObjectCount = 0u,
			.opaqueCapacity = static_cast<uint32_t>(opaqueDrawIndices.size()),
			.alphaCapacity = static_cast<uint32_t>(alphaTestDrawIndices.size()),
			.transparentCapacity = static_cast<uint32_t>(transparentDrawIndices.size()),
			.maxMobileTransparentDraws = kMobileMaxTransparentDraws,
			.transparentOrderingCpuSeeded = !transparentDrawIndices.empty(),
			.materialSortKeysCpuSeeded = true,
			.transparentCapacityOverflow = transparentDrawIndices.size() > kMobileMaxTransparentDraws,
		};
		const bool visibilitySortEnabled = kEnableShippingVisibilitySort && !sceneRenderingSuspended;
		if (visibilitySortEnabled)
		{
			{
				if (m_sort.m_cachedStaticVisibilitySortTopologyVersion != m_scene.topology)
				{
					m_sort.m_cachedStaticVisibilitySortObjects.clear();
					m_sort.m_cachedStaticVisibilitySortKeys.clear();
					const size_t staticSortInputCount =
						opaqueDrawIndices.size() + alphaTestDrawIndices.size();
					m_sort.m_cachedStaticVisibilitySortObjects.reserve(staticSortInputCount);
					m_sort.m_cachedStaticVisibilitySortKeys.reserve(staticSortInputCount);
					const auto appendStaticDraws = [&](std::span<const uint32_t> drawIndices, uint32_t categoryValue)
					{
						for (uint32_t drawIndex : drawIndices)
						{
							MeshHandle meshHandle = kNullMeshHandle;
							if (!m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle))
							{
								continue;
							}

							const MeshRecord* mesh = nullptr;
							if (mesh == nullptr) mesh = m_geometryFeature.sceneMeshPool.tryGet(meshHandle);
							if (mesh == nullptr)
							{
								continue;
							}

							const uint32_t subKey =
								mesh->materialIndex >= 0
									? std::min(static_cast<uint32_t>(mesh->materialIndex), kVisibilitySortKeyMask)
									: kVisibilitySortKeyMask;
							m_sort.m_cachedStaticVisibilitySortObjects.push_back(drawIndex);
							m_sort.m_cachedStaticVisibilitySortKeys.push_back(encodeVisibilitySortKey(categoryValue, subKey));
						}
					};
					appendStaticDraws(opaqueDrawIndices, kVisibilitySortCategoryOpaque);
					appendStaticDraws(alphaTestDrawIndices, kVisibilitySortCategoryAlpha);
					m_sort.m_cachedStaticVisibilitySortTopologyVersion = m_scene.topology;
				}

				// Transparent sort keys are generated on the GPU (shader.visibility_sort_keygen.slang)
				// from GPUSceneObject.worldMatrixRows and this camera position. The CPU only
				// publishes which draws participate and the scene object each one reads.
				m_sort.m_visibilitySortCameraPosition =
					params.cameraUniforms != nullptr ? params.cameraUniforms->cameraPosition : glm::vec3(0.0f);
				const auto snapshot = m_scene.snapshot(m_shadowFeature.shadowContentVersion);
				uint32_t sortSceneObjectCount = snapshot.registry.getObjectCount();
				m_sort.m_visibilitySortInputObjects.clear();
				m_sort.m_visibilitySortInputSceneObjects.clear();
				m_sort.m_visibilitySortInputObjects.reserve(transparentDrawIndices.size());
				m_sort.m_visibilitySortInputSceneObjects.reserve(transparentDrawIndices.size());
				const auto appendTransparentDraws = [&](std::span<const uint32_t> drawIndices)
				{
					for (uint32_t drawIndex : drawIndices)
					{
						MeshHandle meshHandle = kNullMeshHandle;
						if (!m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle))
						{
							continue;
						}

						uint32_t sceneObjectIndex = UINT32_MAX;
						if (drawIndex < snapshot.draws.identities.size())
						{
							sceneObjectIndex = snapshot.draws.identities[drawIndex].sceneObjectIndex;
						}
						if (sceneObjectIndex >= sortSceneObjectCount)
						{
							continue;
						}

						m_sort.m_visibilitySortInputObjects.push_back(drawIndex);
						m_sort.m_visibilitySortInputSceneObjects.push_back(sceneObjectIndex);
					}
				};
				appendTransparentDraws(transparentDrawIndices);
				m_data.m_runtimeStats.batchStats.sortPassCount =
					computeBitonicSortPassCount(static_cast<uint32_t>(m_sort.m_visibilitySortInputObjects.size()));
				m_data.m_runtimeStats.visibilityDiagnostics.sortInputCount =
					static_cast<uint32_t>(m_sort.m_visibilitySortInputObjects.size());
				m_data.m_runtimeStats.visibilityDiagnostics.sortPaddedCount =
					m_sort.m_visibilitySortInputObjects.empty()
						? 0u
						: nextPowerOfTwo(static_cast<uint32_t>(m_sort.m_visibilitySortInputObjects.size()));
			}
		}
		else
		{
			m_sort.m_visibilitySortInputObjects.clear();
			m_sort.m_visibilitySortInputSceneObjects.clear();
		}

		RenderParams gpuParams = params;
		if (options) gpuParams.debugOptions = *options;
		m_screenSpaceFeature.resolveOptions(gpuParams.debugOptions);
		gpuParams.debugOptions.enableBloom &= m_postProcessFeature.bloomEnabled;
		gpuParams.csmCascadeMatricesPrepared = csmCascadeMatricesPrepared;
		m_reconstructionFeature.history.frame.previousTAAJitterUv = m_reconstructionFeature.history.frame.currentTAAJitterUv;
		m_reconstructionFeature.history.frame.currentTAAJitterUv = glm::vec2(0.0f);
		if (params.cameraUniforms != nullptr)
		{
			const shaderio::CameraUniforms unjitteredCamera = *params.cameraUniforms;
			if (!m_reconstructionFeature.history.frame.previousCameraValid)
			{
				m_reconstructionFeature.history.frame.previousCameraUniforms = unjitteredCamera;
				m_reconstructionFeature.history.frame.previousJitteredViewProjection = unjitteredCamera.viewProjection;
			}

			m_reconstructionFeature.history.frame.temporalCameraUniforms = unjitteredCamera;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.prevView = m_reconstructionFeature.history.frame.previousCameraUniforms.view;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.prevProjection = m_reconstructionFeature.history.frame.previousCameraUniforms.projection;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.prevViewProjection = m_reconstructionFeature.history.frame.previousCameraUniforms.viewProjection;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.unjitteredViewProjection = unjitteredCamera.viewProjection;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.unjitteredInverseViewProjection = unjitteredCamera.inverseViewProjection;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.prevUnjitteredViewProjection = m_reconstructionFeature.history.frame.previousCameraUniforms.viewProjection;
			m_reconstructionFeature.history.frame.temporalCameraUniforms.prevJitteredViewProjection = m_reconstructionFeature.history.frame.previousJitteredViewProjection;
			// Decide whether MetalFX temporal upscaling replaces the internal TAA resolve.
			m_reconstructionFeature.history.frame.metalFxTemporalActive = gpuParams.debugOptions.enablePostProcessing
				&& gpuParams.debugOptions.upscalingMode == 3
				&& m_submission.getRHIDevice().getBackendInfo().type == rhi::BackendType::metal
				&& m_submission.getRHIDevice().supportsTemporalUpscaling();
			if (m_reconstructionFeature.history.frame.metalFxTemporalActive)
			{
				static bool loggedMetalFx = false;
				if (!loggedMetalFx)
				{
					loggedMetalFx = true;
					const rhi::Extent2D renderExtent = m_sceneTargets.getSceneExtent();
					const rhi::Extent2D displayExtent = m_sceneTargets.getDisplayExtent();
					LOGI("[METALFX] temporal upscaling active: render=%ux%u -> display=%ux%u (scale=%.2f)",
					     renderExtent.width, renderExtent.height, displayExtent.width, displayExtent.height,
					     gpuParams.debugOptions.renderScale);
				}
			}
			const rhi::Extent2D temporalExtent = m_sceneTargets.getSceneExtent();
			if (m_policy.introSchedule.mode != IntroMode::Reference
				&& gpuParams.debugOptions.enablePostProcessing
				&& (gpuParams.debugOptions.enableTAA || m_reconstructionFeature.history.frame.metalFxTemporalActive)
				&& temporalExtent.width > 0u && temporalExtent.height > 0u)
			{
				const uint64_t jitterIndex = m_reconstructionFeature.history.frame.temporalFrameCounter + 1u;
				const glm::vec2 jitter = (glm::vec2(halton(jitterIndex, 2u), halton(jitterIndex, 3u)) - glm::vec2(0.5f))
					* (2.0f * gpuParams.debugOptions.taaJitterScale);
				const glm::vec2 jitterNdc = glm::vec2(jitter.x / static_cast<float>(temporalExtent.width),
				                                      jitter.y / static_cast<float>(temporalExtent.height));
				m_reconstructionFeature.history.frame.currentTAAJitterUv = jitterNdc * 0.5f;
				if (clipspace::isOrthographicProjection(m_reconstructionFeature.history.frame.temporalCameraUniforms.projection))
				{
					m_reconstructionFeature.history.frame.temporalCameraUniforms.projection[3][0] += jitterNdc.x;
					m_reconstructionFeature.history.frame.temporalCameraUniforms.projection[3][1] += jitterNdc.y;
				}
				else
				{
					m_reconstructionFeature.history.frame.temporalCameraUniforms.projection[2][0] += jitterNdc.x;
					m_reconstructionFeature.history.frame.temporalCameraUniforms.projection[2][1] += jitterNdc.y;
				}
				m_reconstructionFeature.history.frame.temporalCameraUniforms.viewProjection = m_reconstructionFeature.history.frame.temporalCameraUniforms.projection * m_reconstructionFeature.history.frame.temporalCameraUniforms
					.view;
				m_reconstructionFeature.history.frame.temporalCameraUniforms.inverseViewProjection = glm::inverse(m_reconstructionFeature.history.frame.temporalCameraUniforms.viewProjection);
			}
#ifdef MGIP_FRAMEBUFFER_UV
			// The perspective offset multiplies view Z, with clip W = -Z.
			// Orthographic jitter adds a translation instead, so undo it with the opposite sign.
			static_assert(offsetof(shaderio::CameraUniforms, framebufferToUnjitteredUv) == 800);
			auto& temporalCamera = m_reconstructionFeature.history.frame.temporalCameraUniforms;
			const float unjitterSign = clipspace::isOrthographicProjection(temporalCamera.projection) ? -1.0f : 1.0f;
			temporalCamera.framebufferToUnjitteredUv = glm::vec4(
				1.0f / std::max(1u, temporalExtent.width), 1.0f / std::max(1u, temporalExtent.height),
				unjitterSign * m_reconstructionFeature.history.frame.currentTAAJitterUv);
#endif
			gpuParams.cameraUniforms = &m_reconstructionFeature.history.frame.temporalCameraUniforms;

			// MetalFX frame generation: interpolate an extra frame between rendered
			// frames and dual-present. Only meaningful alongside temporal upscaling.
			const bool frameGenRequested =
				gpuParams.debugOptions.frameGeneration && m_reconstructionFeature.history.frame.metalFxTemporalActive;
			if (frameGenRequested)
			{
				rhi::Swapchain::FrameGenerationDesc fgDesc{};
				fgDesc.depth = m_sceneTargets.getSceneDepthImage();
				fgDesc.motion = m_sceneTargets.getVelocityImage();
				// Match MetalFXTemporalUpscaler: velocity is (currentUv - previousUv) in
				// framebuffer UV (Y-down), so X negates and Y keeps +height.
				fgDesc.motionScaleX = -static_cast<float>(temporalExtent.width);
				fgDesc.motionScaleY = static_cast<float>(temporalExtent.height);
				fgDesc.jitterX = -m_reconstructionFeature.history.frame.currentTAAJitterUv.x * static_cast<float>(temporalExtent.width);
				// Match MetalFXTemporalUpscale's jitter sign convention:
				// projection[2][0/1] += jitterNdc shifts NDC by -jitterNdc -> fb X shift is
				// -jitterUv.x * W, fb Y shift is +jitterUv.y * H (Y-flip cancels the minus).
				fgDesc.jitterY = m_reconstructionFeature.history.frame.currentTAAJitterUv.y * static_cast<float>(temporalExtent.height);
				const glm::mat4& proj = params.cameraUniforms->projection;
				fgDesc.fovRadians = 2.0f * std::atan(1.0f / proj[1][1]);
				// Reversed-Z [0,1] perspective depth row: near = B/(1+A), far = B/A.
				const float projA = proj[2][2];
				const float projB = proj[3][2];
				fgDesc.nearZ = (1.0f + projA) != 0.0f ? projB / (1.0f + projA) : 0.1f;
				fgDesc.farZ = projA != 0.0f ? projB / projA : 1000.0f;
				fgDesc.aspect = static_cast<float>(temporalExtent.width)
					/ static_cast<float>(std::max(1u, temporalExtent.height));
				m_submission.configureFrameGeneration(true, fgDesc);
			}
			else
			{
				m_submission.configureFrameGeneration(false, {});
			}
		}
		{
			if (m_peerScene.isMeshletRenderingActive())
			{
				gpuParams.debugOptions.enableGPUOcclusionCulling = params.debugOptions.enableGPUMeshletOcclusionCulling;
			}
			m_reconstructionFeature.history.frame.lastHiZCameraDeltaDistance = 0.0f;
			m_reconstructionFeature.history.frame.lastHiZFastCameraFallbackTriggered = false;
			if (params.cameraUniforms != nullptr)
			{
				const glm::vec3 cameraPosition = params.cameraUniforms->cameraPosition;
				if (m_reconstructionFeature.history.frame.hiZCameraHistoryValid)
				{
					m_reconstructionFeature.history.frame.lastHiZCameraDeltaDistance = glm::length(cameraPosition - m_reconstructionFeature.history.frame.lastHiZCameraPosition);
					m_reconstructionFeature.history.frame.lastHiZFastCameraFallbackTriggered =
						m_reconstructionFeature.history.frame.lastHiZCameraDeltaDistance > kHiZFastCameraFallbackDistance;
					if (m_reconstructionFeature.history.frame.lastHiZFastCameraFallbackTriggered)
					{
						gpuParams.debugOptions.enableGPUOcclusionCulling = false;
					}
				}
				m_reconstructionFeature.history.frame.lastHiZCameraPosition = cameraPosition;
				m_reconstructionFeature.history.frame.hiZCameraHistoryValid = true;
			}
			const bool publishViews = !sceneRenderingSuspended && m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects;
			gpuParams.visibilityInputs = publishViews ? &m_peerVisibility.m_visibilityInputs : nullptr;
			gpuParams.frameTargets = publishViews ? &m_data.m_frameTargets : nullptr;
			if (sceneRenderingSuspended || publishViews)
			{
				gpuParams.gltfModel = nullptr;
			}
		}

		FramePublication publication{};
        struct Finalize {
            FramePolicy& policy;
            rhi::Queue& queue;
            void finish(rhi::SubmissionToken token) {
                if(policy.onSubmission){
                    auto callback=std::move(policy.onSubmission);
                    policy.onSubmission={};
                    callback(queue,token);
                }
            }
            ~Finalize(){finish({});}
        } pending{m_policy,m_submission.m_runtime.frameScheduler.queue()};
		const bool frameSubmitted = submitPassGraph(
			gpuParams, [&](const FrameContext& frame) {
				prepareFrameSlot(life, frame, params, gpuParams, visibilitySortEnabled, publication);
			});
		if (!frameSubmitted)
		{
			return false;
		}
		pending.finish(executor().execution().submission);
		m_sceneTargets.outputState.commit(m_sceneTargets.getOutputTextureImage(), executor(), kPassOutputHandle);
		commitFrame(params, gpuParams, output, safeObjectCount, historyAttempt, publication);
		// Present cannot roll back an already submitted graph, including on exceptions.
		m_submission.presentFrame();
		return frameSubmitted;
	}

	void FramePreparation::prepareFrameSlot(PipelineLifecycle& life, const FrameContext& frame, const RenderParams& params, RenderParams& gpuParams, bool visibilitySortEnabled, FramePublication& publication)
	{
		auto& [preparedFrameIndex, images, preparedClusterStatsProducer] = publication;
		const uint32_t frameIndex = frame.frameIndex;
		ASSERT(frame.isValid(), "GPU-driven frame-slot callback requires a valid FrameContext");
		ASSERT(preparedFrameIndex == std::numeric_limits<uint32_t>::max(),
		       "GPU-driven frame-slot callback must run exactly once");
		ASSERT(frameIndex == m_deviceState.getCurrentFrameIndexHint(),
		       "GPU-driven frame-slot callback must use FrameSubmission's current frame index");
		const uint32_t frameSlotCount = m_submission.getFrameResourceCount();
		ASSERT(frameSlotCount > 0u && frameIndex < frameSlotCount,
		       "GPU-driven callback frame index must map to the authoritative frame ring");
		ASSERT(frameSlotCount == m_lightingFeature.lightResources.getFrameCount(),
		       "GPU-driven light resources must exactly match the FrameSubmission frame ring");

		// prepareFrameResources has waited for the prior submission that owned this
		// physical slot, so its readback is complete before the slot is reused.
		m_lightingFeature.lightResources.cacheClusterStats(frameIndex);

		// The slot has retired and is about to record a new producer frame.
		// Clear temporal publication metadata before any pass can early-out;
		// GBuffer republishes only after the current raw culling dispatch is
		// known to have been recorded for this topology generation.
		m_peerVisibility.invalidateSortedBootstrapState(frameIndex);
		m_peerVisibility.invalidateRawCullingBootstrapState(frameIndex);
		if (frameIndex < m_sort.m_transparentVisibilityPatchFrames.size())
		{
			m_sort.m_transparentVisibilityPatchFrames[frameIndex].prefixReuseBarrierPending = false;
		}

		// FrameSubmission has completed any internal resize/rebuild before invoking this
		// callback. Refresh every scene handle and then rewrite all pass bindings so no
		// descriptor or PassExecutor entry can retain a destroyed pre-resize view.
		m_peerScene.refreshSceneView();
		if (shouldUpdateCSMCascadeMatrices(gpuParams))
		{
			// Match the pre-wait path. TAA modifies only the rendering camera.
			m_peerLighting.updateCSMShadowMatrices(params);
		}
		else
		{
			m_peerLighting.publishShadowLightingSnapshot();
		}
		// A301: scene-derived visibility inputs are only final after m_peerScene.refreshSceneView().
		// This callback is not resize-only: RasterTypes::renderWithPassExecutor calls
		// onFrameSlotReady() once per recorded frame, after prepareFrameResources(), so
		// every frame republishes both the scene view and these visibility inputs.
		m_peerVisibility.publishVisibilityFrame(frameIndex);
		for (size_t gbufferIndex = 0; gbufferIndex < images.gBufferImages.size(); ++gbufferIndex)
		{
			images.gBufferImages[gbufferIndex] = m_data.m_frameTargets.surface.gbufferImages[gbufferIndex];
		}
		images.sceneColorHdrImage = m_data.m_frameTargets.surface.sceneColorHdrImage;
		images.velocityImage = m_data.m_frameTargets.temporal.velocityImage;
		images.csmImage = m_peerLighting.getCSMShadowResources().getCascadeImage();
		const uint32_t historyWriteIndex = m_reconstructionFeature.history.frame.taaHistoryWriteIndex;
		const uint32_t historyReadIndex = historyWriteIndex ^ 1u;
		images.historyReadIndex = historyReadIndex;
		images.historyWriteIndex = historyWriteIndex;
		m_data.m_frameTargets.temporal.sceneColorHistoryReadImage = m_sceneTargets.getSceneColorHistoryImage(historyReadIndex);
		m_data.m_frameTargets.temporal.sceneColorHistoryReadView = m_sceneTargets.getSceneColorHistoryView(historyReadIndex);
		m_data.m_frameTargets.temporal.sceneColorHistoryWriteImage = m_sceneTargets.getSceneColorHistoryImage(historyWriteIndex);
		m_data.m_frameTargets.temporal.sceneColorHistoryWriteView = m_sceneTargets.getSceneColorHistoryView(historyWriteIndex);
		bindStaticPassResources(executor());
		executor().bindTexture({
			.handle = kPassDepthPyramidHandle,
			.rhiTexture = m_surfaceFeature.hiZDepthPyramid.getImageHandle(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::Undefined,
			.isSwapchain = false,
		});
		life.bindIndirectLightingPassResources(executor());
		const std::array<rhi::TextureHandle, 9> bloomResources{
			m_sceneTargets.getBloomHalfImage(),
			m_sceneTargets.getBloomQuarterImage(),
			m_sceneTargets.getBloomEighthImage(),
			m_sceneTargets.getBloomSixteenthImage(),
			m_sceneTargets.getBloomThirtySecondImage(),
			m_sceneTargets.getBloomUpsampleSixteenthImage(),
			m_sceneTargets.getBloomUpsampleEighthImage(),
			m_sceneTargets.getBloomUpsampleQuarterImage(),
			m_sceneTargets.getBloomOutputImage(),
		};
		for (size_t bloomIndex = 0; bloomIndex < bloomResources.size(); ++bloomIndex)
		{
			images.bloomImages[bloomIndex] =
				bloomResources[bloomIndex];
		}

		m_peerGi.prepareProbeFrame(params);

		// FrameSubmission invokes this only after prepareFrameResources has waited/
		// begun frameIndex and before beginCommandRecording()/drawFrame(). Keep every
		// GPU-driven per-slot mapped write, descriptor update, and indexed pass binding here.
		m_peerScene.preparePersistentDrawData();
		m_peerScene.uploadPersistentDrawData(frameIndex);
		m_peerLighting.updateSceneLights(m_peerGi, life, params, frameIndex);
		m_data.m_runtimeStats.visibilityDiagnostics.currentGPUCullingObjectCount =
			m_streams.getGPUCullingObjectCount(frameIndex);
		m_data.m_runtimeStats.visibilityDiagnostics.previousGPUCullingObjectCount =
			m_peerVisibility.getPreviousGPUCullingObjectCount(frameIndex);
		executor().bindTexture({
			.handle = kPassVelocityHandle,
			.rhiTexture = m_data.m_frameTargets.temporal.velocityImage,
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.velocityResourceState.state,
			.isSwapchain = false,
		});
		const rhi::TextureHandle historyReadTexture = m_data.m_frameTargets.temporal.sceneColorHistoryReadImage;
		const rhi::TextureHandle historyWriteTexture = m_data.m_frameTargets.temporal.sceneColorHistoryWriteImage;
		images.historyReadImage = historyReadTexture;
		m_reconstructionFeature.history.sceneColorHistoryStates[historyReadIndex].track(images.historyReadImage);
		images.historyWriteImage = historyWriteTexture;
		m_reconstructionFeature.history.sceneColorHistoryStates[historyWriteIndex].track(images.historyWriteImage);
		executor().bindTexture({
			.handle = kPassSceneColorHistoryReadHandle,
			.rhiTexture = historyReadTexture,
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.sceneColorHistoryStates[historyReadIndex].state,
			.isSwapchain = false,
			.contentValid = m_reconstructionFeature.history.frame.taaHistoryValid,
		});
		executor().bindTexture({
			.handle = kPassSceneColorHistoryWriteHandle,
			.rhiTexture = historyWriteTexture,
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.sceneColorHistoryStates[historyWriteIndex].state,
			.isSwapchain = false,
		});

		if (visibilitySortEnabled)
		{
			ASSERT(frameIndex < m_sort.m_visibilitySortFrames.size(),
			       "Visibility-sort resources must match the FrameSubmission frame ring");
			m_peerVisibility.prepareVisibilitySortInputs(frameIndex);
			if (frameIndex < m_sort.m_visibilitySortFrames.size())
			{
				const VisibilitySortFeature::VisibilitySortFrameResources& sortResources = m_sort.m_visibilitySortFrames[frameIndex];
				executor().bindBuffer({
					.handle = kPassSortKeyBufferHandle,
					.rhiBuffer = sortResources.keyBuffer,
				});
				executor().bindBuffer({
					.handle = kPassSortValueBufferHandle,
					.rhiBuffer = sortResources.valueBuffer,
				});
			}
		}
		else
		{
			executor().bindBuffer({
				.handle = kPassSortKeyBufferHandle,
				.rhiBuffer = {},
			});
			executor().bindBuffer({
				.handle = kPassSortValueBufferHandle,
				.rhiBuffer = {},
			});
		}

		life.updateIndirectLightingDescriptors(frameIndex);
		preparedClusterStatsProducer = gpuParams.debugOptions.enableClusteredLighting
			&& !m_lightingFeature.clusteredLightCullingPipeline.isNull()
			&& !m_peerLighting.getLightCoarseCullingArgumentTable(frameIndex).isNull()
			&& !m_peerLighting.getClusterStatsBufferHandle(frameIndex).isNull()
			&& !m_peerLighting.getClusterStatsReadbackBufferHandle(frameIndex).isNull();
		preparedFrameIndex = frameIndex;
	}

	void FramePreparation::commitFrame(const RenderParams& params, const RenderParams& gpuParams, RenderOutput* output, uint32_t safeObjectCount, FrameHistory::Attempt& historyAttempt, FramePublication& publication)
	{
		const auto preparedFrameIndex = publication.preparedFrameIndex;
		const auto& images = publication.images;
		const bool preparedClusterStatsProducer = publication.preparedClusterStatsProducer;
		if (!historyAttempt.publishSubmission(executor().execution(), preparedFrameIndex,
		                                      gpuParams.debugOptions.enablePostProcessing && gpuParams.debugOptions.enableTAA))
			throw std::logic_error("Temporal history requires a submitted execution for the prepared frame slot");
		ASSERT(preparedFrameIndex != std::numeric_limits<uint32_t>::max(),
		       "Submitted GPU-driven frame must retain its prepared frame index");
		ASSERT(images.historyReadIndex < m_reconstructionFeature.history.sceneColorHistoryStates.size()
			&& images.historyWriteIndex < m_reconstructionFeature.history.sceneColorHistoryStates.size(),
		       "Submitted GPU-driven frame must retain its physical TAA history parity");
		m_peerScene.commitSubmittedSceneTransformHistory();
		m_reconstructionFeature.history.publish(executor(), images, m_sceneTargets.getSceneDepthImage());
		const uint32_t frameIndex = preparedFrameIndex;
		// renderWithPassExecutor returns only after submitting the recorded graph.
		// Publish this slot's producer only now; its next cache occurs after the
		// FrameScheduler waits for this exact physical slot's submission token.
		m_lightingFeature.lightResources.markClusterStatsProducerSubmitted(frameIndex, preparedClusterStatsProducer);
		FrameDiagnostics{
			m_surfaceFeature,
			m_shadowFeature,
			m_lightingFeature,
			m_screenSpaceFeature,
			m_reconstructionFeature,
			m_postProcessFeature,
			m_sceneTargets,
			m_streams,
			m_temporal,
			m_data,
			m_peerLighting,
			m_peerVisibility,
		}.publish(frameIndex, safeObjectCount, gpuParams);
		updateOwnershipDiagnostics(frameIndex, safeObjectCount);
		if (params.cameraUniforms != nullptr)
		{
			m_reconstructionFeature.history.frame.previousCameraUniforms = *params.cameraUniforms;
			m_reconstructionFeature.history.frame.previousJitteredViewProjection = m_reconstructionFeature.history.frame.temporalCameraUniforms.viewProjection;
			m_reconstructionFeature.history.frame.previousCameraValid = true;
		}
		++m_reconstructionFeature.history.frame.temporalFrameCounter;
		if (output)
		{
			const auto execution = executor().execution();
			output->recorded = true;
			output->submission = execution.submission;
			output->frameNumber = execution.frameNumber;
			output->renderExtent = m_sceneTargets.getSceneExtent();
#ifdef MGIP_DIRECT_PRESENT
			// The swapchain is already submitted. Never publish stale offscreen contents.
			if (m_postProcessFeature.finalColorPass && m_postProcessFeature.finalColorPass->presentsDirectly())
				return;
#endif
			output->color = executor().getTextureRHIHandle(kPassOutputHandle);
			if (!output->color.isNull())
			{
				output->outputExtent = m_sceneTargets.getDisplayExtent();
				output->format = m_sceneTargets.getOutputTextureFormat();
				output->colorSpace = OutputColorSpace::displayReferredSdr;
				output->terminalState = executor().terminalTextureState(kPassOutputHandle);
				output->contentValid = executor().textureContentValid(kPassOutputHandle);
			}
		}
	}
}
