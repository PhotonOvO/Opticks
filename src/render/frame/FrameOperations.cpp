#include "FrameTuning.h"
#include "../diagnostics/OwnershipDiagnostics.h"
#include "../renderer/IRenderer.h"
#include "FrameOperations.h"
#include "../pipelines/RendererPipelines.h"
#include "../gpu_scene/SceneUploadMath.h"
#include "../../loader/GltfLoader.h"
#include "../../core/ProfilerMarkers.h"
#include "../resources/ArgumentTables.h"
#include "../resources/BatchUploadContext.h"
#include "../view/ClipSpaceConvention.h"
#include "../resources/EmbeddedShaderLibrary.h"
#include "../gpu_scene/MeshSDFQuality.h"
#include "../resources/UploadUtils.h"
#include "../../loader/Ktx2Loader.h"
#include "../../loader/SDFLoader.h"
#include "../gpu_scene/SceneUploadPlan.h"


#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <unordered_map>
#include <utility>

namespace demo
{
	using namespace frame_detail;
	namespace
	{

		constexpr bool kEnableExperimentalMeshletPath = true;

		[[nodiscard]] rhi::TextureAspect sceneDepthTextureAspect(rhi::TextureFormat format)
		{
			switch (format)
			{
			case rhi::TextureFormat::d24UnormS8:
			case rhi::TextureFormat::d32SfloatS8:
				return rhi::TextureAspect::depthStencil;
			case rhi::TextureFormat::d16Unorm:
			case rhi::TextureFormat::d32Sfloat:
			default:
				return rhi::TextureAspect::depth;
			}
		}

		// Visibility-patch synchronization contract:
		// 1. Every prefix producer is followed by compute-write -> compute-read
		//    visibility before the next scan/final dispatch consumes its output.
		//    The compute execution dependency also orders the alternating
		//    write-after-read side of the ping-pong pair.
		// 2. Reusing the pair for another category requires an explicit
		//    compute-read -> compute-write dependency before mode 0 overwrites A.
		// 3. Final indirect/count output remains compute-write -> draw-indirect-read.
		void recordVisibilityPatchScanReadAfterWriteBarrier(rhi::CommandBuffer& cmdBuffer)
		{
			cmdBuffer.barrier(rhi::StageFlags::compute,
			                  rhi::StageFlags::compute,
			                  rhi::HazardFlags::bufferWrites);
		}

		void recordVisibilityPatchPrefixReuseWriteAfterReadBarrier(rhi::CommandBuffer& cmdBuffer)
		{
			cmdBuffer.barrier(rhi::StageFlags::compute,
			                  rhi::StageFlags::compute,
			                  rhi::HazardFlags::readBeforeWrite);
		}

		void recordVisibilityPatchIndirectReadBarrier(rhi::CommandBuffer& cmdBuffer)
		{
			cmdBuffer.barrier(rhi::StageFlags::compute,
			                  rhi::StageFlags::commandInput,
			                  rhi::HazardFlags::drawArguments | rhi::HazardFlags::bufferWrites);
		}


	} // namespace




	OverlayInteraction::~OverlayInteraction() = default;

	void PipelineLifecycle::init(void* window, rhi::Surface& surface, bool vSync, std::unique_ptr<ScreenOverlay> overlay)
	{
		VKDEMO_CPU_SCOPE("Renderer.Init");
		m_submission.init(window, surface, vSync);
		validateProgram(&surface);
		m_peerUi.m_imguiHost.init(
			m_submission.getRHIDevice(),
			m_submission.getSwapchainImageFormat(),
			m_submission.getFrameResourceCount(),
			window, std::move(overlay));
		m_peerScene.m_sceneResources.attachImGuiRenderer(m_peerUi.m_imguiHost.renderer());
        try
        {
            initRendererResources();
        }
        catch (...)
        {
            // The display only owns a fully initialized pipeline.
            shutdown(surface);
            throw;
        }
        if (!m_peerUi.m_imguiHost.isInitialized())
            (void)m_peerFrame.executor().setPassEnabled(*m_data.presentation.overlay, false);
	}

	void PipelineLifecycle::validateProgram(rhi::Surface* surface)
	{
		const auto& device = m_submission.getRHIDevice();
		const char* error = validateRenderer(m_program.type, device.getBackendInfo().type, device.queryCapabilities());
		if (!error) return;
		if (surface) m_submission.shutdown(*surface);
		else m_submission.shutdownHeadless();
		throw std::runtime_error(error);
	}

	void PipelineLifecycle::initHeadless(rhi::Extent2D extent, rhi::TextureFormat format)
	{
		VKDEMO_CPU_SCOPE("Renderer.InitHeadless");
		m_submission.initHeadless(extent, format);
		validateProgram(nullptr);
		initRendererResources();
		// No WSI: the present and ImGui passes must never record acquire/present.
		(void)m_peerFrame.executor().setPassEnabled(*m_data.presentation.present, false);
		(void)m_peerFrame.executor().setPassEnabled(*m_data.presentation.overlay, false);
	}

	void LightingSetup::initCSMShadowResources()
	{
		m_shadowFeature.initCSMShadowResources({m_submission, m_uniforms, m_tables});
	}

	void LightingSetup::shutdownCSMShadowResources()
	{
		m_shadowFeature.shutdownCSMShadowResources({m_submission, m_uniforms, m_tables});
	}

	void LightingSetup::publishShadowLightingSnapshot() noexcept
	{
		m_shadowFeature.publishShadowLightingSnapshot({m_submission, m_uniforms, m_tables});
	}

	void LightingSetup::updateCSMShadowMatrices(const RenderParams& params)
	{
		const shaderio::CameraUniforms* csmCamera =
			params.cullingCameraUniforms != nullptr
				? params.cullingCameraUniforms
				: params.cameraUniforms;
		if (csmCamera == nullptr)
		{
			return;
		}

		const RasterTypes::Aabb sceneBounds = m_data.m_sceneView.sceneBoundsValid
			? RasterTypes::Aabb{
				.min = m_data.m_sceneView.sceneBoundsMin,
				.max = m_data.m_sceneView.sceneBoundsMax,
				.valid = true,
			}
			: m_uniforms.computeSceneBounds(params.gltfModel, params.visibilityInputs == &m_peerVisibility.m_visibilityInputs ? &m_data.m_sceneView : nullptr);
		m_shadowFeature.updateCascades({m_submission, m_uniforms, m_tables}, params, *csmCamera, sceneBounds.min, sceneBounds.max, sceneBounds.valid);
	}

	shaderio::ShadowCullPushConstants VisibilitySetup::buildShadowCullPushConstants(
		uint32_t cascadeIndex, uint32_t objectCount) const
	{
		return m_shadowFeature.buildShadowCullPushConstants(cascadeIndex, objectCount);
	}

	void PipelineLifecycle::initRendererPipelines()
	{
		rasterPipelines().rebuild();
	}

	const char* FramePreparation::rasterFallbackReason(const RendererSupport& support) const
	{
		const auto& gi = m_peerGi.getDDGIConfig();
		if ((gi.rtgiEnabled && (!support.rtgi || (gi.rtgiReflectionsEnabled && !support.reflections))) || (gi.rtaoEnabled && !support.rayTracedAO)
		    || (gi.hybridRTDirectLightingEnabled && !support.directLighting)
		    || (gi.flaxGIHardwareRayTracing && !usesHybridGraph()))
		{
			return "Requested ray effects unavailable on this renderer";
		}
		if ((gi.rtgiEnabled || gi.hybridRTDirectLightingEnabled || gi.rtaoEnabled)
		         && !m_peerGi.accelerationReady())
		{
			return "Ray effects are waiting for scene acceleration structures";
		}
		if (support.type == RendererType::hmobile && !usesHybridGraph())
		{
			return support.diagnostic;
		}

		return nullptr;
	}

	RendererSupport IndirectLighting::rendererSupport() const
	{
		RendererSupport info{.type = m_product};
		if (!m_submission.hasRHIDevice()) return info;
		const auto& device = m_submission.getRHIDevice();
		info.backend = device.getBackendInfo().type;
		info.initialized = true;
		info.apiRayQuery = device.queryCapabilities().rayQueryInCompute;
		info.temporalUpscaling = device.supportsTemporalUpscaling();
		if (m_data.m_useHybridGraph && info.apiRayQuery)
		{
			info.probeGI = m_product == RendererType::hmobile;
			info.rtgi = m_reconstructionFeature.signalReconstruction.isReady() && !m_rays->passes.rtgiPipeline.isNull() && !m_policy.targets.rtgiDiffuseRawView.isNull();
			info.reflections = info.rtgi && !m_rays->passes.rtReflectionPipeline.isNull();
			info.rayTracedAO = m_reconstructionFeature.signalReconstruction.isReady() && m_rays->passes.stochasticDirectLightFeature.isRTAOReady();
			info.directLighting = m_reconstructionFeature.signalReconstruction.isReady() && m_rays->passes.stochasticDirectLightFeature.isDirectLightReady();
			info.reference = isIntroReferenceAvailable();
            info.unifiedIndirect = !m_rays->passes.introIndirectPipeline.isNull();
		}
		return info;
	}

	void PipelineLifecycle::initRendererResources()
	{
#if DEMO_FRONTIER_DXIL_PT || DEMO_HAS_RTGI_KERNEL || DEMO_HAS_INTRO_REFERENCE_KERNEL || DEMO_HAS_RTAO_KERNEL || DEMO_HAS_RT_DIRECT_LIGHT_KERNEL
		m_rays = m_program.select(m_submission.getRHIDevice().queryCapabilities().rayQueryInCompute);
#else
		m_rays = m_program.select(false);
#endif
		m_data.m_useHybridGraph = m_rays != nullptr;
		m_peerFrame.resetTemporalAndPersistentTextureStates();
		const uint32_t frameSlotCount = m_submission.getFrameResourceCount();
		ASSERT(frameSlotCount > 0u, "GPU-driven renderer requires at least one frame resource slot");
		m_peerLighting.initCSMShadowResources();
		m_peerFrame.syncCSMShadowPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_peerFrame.syncShadowAtlasPassBindings(m_deviceState.getCurrentFrameIndexHint());
		initRendererPipelines();
		m_scene.registry.init(&m_submission.getRHIDevice(), frameSlotCount);
		m_peerLighting.initLightingResources();
		m_peerLighting.initIBLResources();
		m_geometryFeature.enableExperimentalMeshletPath = kEnableExperimentalMeshletPath;
		if (m_geometryFeature.enableExperimentalMeshletPath)
		{
			m_geometryFeature.meshletBuffer.init(&m_submission.getRHIDevice());
		}
		m_surfaceFeature.hiZDepthPyramid.init(m_submission.getRHIDevice(), frameSlotCount, m_sceneTargets.getSceneExtent());

		m_surfaceFeature.createPasses(DepthPrepass::Bindings{
			.recordVisibilitySource = [this](bool usedPreviousFrameIndirect,
			                                 bool usedSortedBootstrap,
			                                 uint32_t previousObjectCount,
			                                 uint32_t opaqueMaxDrawCount,
			                                 uint32_t alphaMaxDrawCount)
			{
				m_peerVisibility.recordDepthPrepassVisibilitySource(usedPreviousFrameIndirect,
				                                   usedSortedBootstrap,
				                                   previousObjectCount,
				                                   opaqueMaxDrawCount,
				                                   alphaMaxDrawCount);
			},
		},
			DepthPyramidPass::Bindings{
			.device = m_submission.hasRHIDevice() ? &m_submission.getRHIDevice() : nullptr,
			.pyramid = &m_surfaceFeature.hiZDepthPyramid,
		},
			GBufferPass::Bindings{
			.localReadSupported = m_submission.getRHIDevice().queryCapabilities().tileLocalRead,
#ifdef DEMO_HAS_TVB2
            .collectTVB2 = [this](TVB2Target& target, std::vector<TVB2Instance>& instances)
            {
                if (!m_surfaceFeature.tvb2Enabled) return false;
                // Meshlets share one scene object and one original MeshPool index range.
                std::vector<bool> seen(m_scene.registry.getObjectCount());
                auto& pool = m_peerScene.getMeshPool();
                for (uint32_t index : m_peerScene.getOpaqueDrawIndices())
                {
                    if (index >= m_scene.persistentDrawData.size() || index >= m_scene.draws.identities.size())
                        return false;
                    GPUSceneRegistrationDesc object{};
                    const auto handle = m_scene.draws.identities[index].registryObjectHandle;
                    uint32_t dense{};
                    if (!m_scene.registry.tryGetDenseIndex(handle,dense) || dense >= seen.size()) return false;
                    if (seen[dense]) continue;
                    seen[dense] = true;
                    if (!m_scene.registry.tryGetRegistrationDesc(handle, object)) return false;
                    if (!object.visible) continue;
                    const auto* mesh = pool.tryGet(object.meshHandle);
                    if (!mesh || mesh->vertexStride != 48 || mesh->alphaMode || mesh->indexCount % 3)
                        return false;
                    if (mesh->indexCount) instances.push_back({mesh,&m_scene.persistentDrawData[index]});
                }
                target = {&m_submission.getRHIDevice(),m_surfaceFeature.pipelines.gbufferArgumentLayouts[0],
                          m_sceneTargets.getGBufferFormats(),m_sceneTargets.getSceneDepthFormat(),
                          m_sceneTargets.getSceneExtent()};
                return !instances.empty();
            },
#endif
			.publishRawCullingBootstrap = [this](uint32_t frameIndex, uint32_t objectCount)
			{
				m_peerVisibility.publishRawCullingBootstrapStateForFrame(frameIndex, objectCount);
			},
			.recordRawVisibilitySource = [this](bool usedRawCullingStream, uint32_t objectCount)
			{
				m_peerVisibility.recordGBufferRawVisibilitySource(usedRawCullingStream, objectCount);
			},
		},
			ForwardPass::Bindings{
			.ensurePersistentIndirectStream = [this](uint32_t frameIndex, uint32_t requiredDrawCount)
			{
				m_peerVisibility.ensurePersistentIndirectStream(frameIndex, requiredDrawCount);
				return m_streams.getPersistentIndirectStreamBufferRHIHandle(frameIndex);
			},
			.dispatchVisibilityPatch = [this](rhi::CommandBuffer& commandBuffer,
			                                  uint32_t frameIndex,
			                                  rhi::BufferHandle targetIndirectBuffer,
			                                  uint32_t categoryValue,
			                                  uint32_t outputOffset,
			                                  uint32_t outputCapacity)
			{
				return m_peerVisibility.prepareAndDispatchVisibilityPatch(commandBuffer,
				                                         frameIndex,
				                                         targetIndirectBuffer,
				                                         categoryValue,
				                                         outputOffset,
				                                         outputCapacity);
			},
			.recordVisibilityPatch = [this](bool patched,
			                                uint32_t transparentCapacity,
			                                uint32_t totalPersistentCapacity)
			{
				m_peerVisibility.recordForwardVisibilityPatch(patched, transparentCapacity, totalPersistentCapacity);
			},
		},
			VelocityPass::Bindings{
			.device = m_submission.hasRHIDevice() ? &m_submission.getRHIDevice() : nullptr,
			.velocityPipeline = m_surfaceFeature.velocityPipeline,
		});
		m_peerFrame.syncDepthPrepassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_geometryFeature.createPasses();
		if (kEnableShippingVisibilitySort)
		{
			m_sort.createPasses();
			m_sort.bind(m_deviceState.getCurrentFrameIndexHint());
		}
		m_lightingFeature.createPasses(LightPass::Bindings{
			.lightPipeline = m_lightingFeature.lightHdrPipeline,
		},
			SkyboxPass::Bindings{
			.skyboxPipeline = m_lightingFeature.skyboxPipeline,
		});
		m_lightingFeature.bindClusters(m_deviceState.getCurrentFrameIndexHint());
		m_shadowFeature.createPasses(ShadowAtlasPass::Bindings{
			.setAllocatedTiles = [this](uint32_t tiles) { m_peerVisibility.setShadowAtlasAllocatedTiles(tiles); },
		});
		m_peerFrame.syncCSMShadowPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_peerFrame.syncShadowAtlasPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_peerFrame.syncGBufferPassBindings(m_deviceState.getCurrentFrameIndexHint());
		createScreenPasses(m_data.m_frameTargets);
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
		if (m_data.m_useHybridGraph)
		{
			m_radianceCacheFeature.createRayPasses(SHaRCUpdatePass::Bindings{
				.furnaceEnvironmentView = [this]() { return m_peerGi.getRTGIFurnaceEnvironmentView(); },
			});
			m_peerGi.syncSHaRCUpdatePassBindings(m_deviceState.getCurrentFrameIndexHint());
			m_peerGi.syncSHaRCResolvePassBindings();
			m_rays->passes.createPasses(RTGITracePass::Bindings{
				.acquireArgumentTables = [this](const RTGITraceArgumentInputs& inputs)
				{
					return m_peerGi.acquireRTGITraceArgumentTables(
						inputs.frameIndex,
						inputs.variantIndex,
						inputs.environmentView,
						inputs.gbufferPackedView,
						inputs.sceneDepthView,
						inputs.instanceShadingBuffer,
						inputs.gbuffer0View,
						inputs.vertexArenaBuffer,
						inputs.indexArenaBuffer,
						inputs.pointLightBuffer,
						inputs.spotLightBuffer,
						inputs.prevHDRView,
						inputs.tlas,
						inputs.prevDepthView,
						inputs.materialBuffer,
						inputs.activeReflectionTilesBuffer,
						inputs.radianceCacheReadBuffer,
						inputs.radianceCacheWriteBuffer,
						inputs.sharcHashEntriesBuffer,
						inputs.bindlessMaterialTextures,
						inputs.outputView,
						inputs.specularOutputView,
						inputs.linearSampler,
						inputs.cbvBuffer,
						inputs.cbvOffset,
						inputs.cbvSize);
				},
				.maybeRecordFurnaceReadback = [this](rhi::CommandBuffer& cmd, uint64_t frameNumber)
				{
					m_peerGi.maybeRecordRTGIFurnaceReadback(cmd, frameNumber);
				},
				.furnaceAlbedoOverride = [this]() { return m_peerGi.getRTGIFurnaceAlbedoOverride(); },
				.furnaceNormalMode = [this]() { return m_peerGi.isRTGIFurnaceNormalMode(); },
				.furnaceHitMode = [this]() { return m_peerGi.isRTGIFurnaceHitMode(); },
				.furnaceEnvironmentView = [this]() { return m_peerGi.getRTGIFurnaceEnvironmentView(); },
				.furnaceWhiteInstanceBuffer = [this]() { return m_peerGi.getRTGIFurnaceWhiteInstanceBuffer(); },
			});
			m_debugDrawFeature.debugQuad.record = [this](const PassContext& context) { m_peerGi.recordPTDebugQuad(context); };
			if (m_program.referenceRecorder && m_peerGi.isIntroReferenceAvailable())
				*m_program.referenceRecorder = [this](const PassContext& context) {
					if (!m_peerGi.recordIntroReference(context))
						throw std::runtime_error("Path tracing did not produce HDR output");
				};
			m_peerGi.syncRTGITracePassBindings(m_deviceState.getCurrentFrameIndexHint());
			m_reconstructionFeature.createDenoise();
			m_peerGi.syncRTGIDenoisePassBindings();
		}
		if (m_data.m_useHybridGraph) m_surfaceFeature.createHistoryCapture(m_reconstructionFeature.history.surface);
		m_radianceCacheFeature.createPasses(FlaxDDGIPass::Bindings{
			.isFlaxStyleDDGIRequested = [this]() { return m_peerGi.isFlaxStyleDDGIRequested(); },
			.registerDebugTexture = [this](rhi::TextureViewHandle view)
			{
				return static_cast<uint64_t>(m_peerUi.registerDebugTexture(view));
			},
			.unregisterDebugTexture = [this](uint64_t textureId)
			{
				m_peerUi.unregisterDebugTexture(textureId);
			},
			.noteSubstituteSuppressed = [this]() { m_peerGi.noteSubstituteSuppressed(RTSubstituteWork::flaxDDGI); },
			.noteSubstituteExecuted = [this]() { m_peerGi.noteSubstituteExecuted(RTSubstituteWork::flaxDDGI); },
			.disarmFlaxSingleStep = [this]() { m_peerGi.disarmFlaxSingleStep(); },
		});
		m_peerGi.syncGlobalSDFPassBindings();
		m_debugDrawFeature.createPasses(DDGIDebugPass::Bindings{
			.getPublishedOutputSelection = [&gi = m_radianceCacheFeature]() { return gi.publishedOutput(); },
		});
		m_peerGi.syncDDGIDebugPassBindings();
		m_peerGi.syncFlaxDDGIPassBindings();
		m_peerFrame.syncForwardPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_reconstructionFeature.createTemporal(TAAResolvePass::Bindings{
			.onHistoryWritten = [this]() { m_peerFrame.markTAAResolveHistoryWrittenThisFrame(); },
			.setMetalFxHistoryValid = [this](bool valid) { m_peerFrame.setMetalFxHistoryValid(valid); },
		});
		m_postProcessFeature.createPasses();
		m_temporal.syncPostProcessPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_data.presentation.create(PresentPass::Bindings{
			.presentation = m_submission.getPresentation(),
			.getSwapchainExtent = [this]() { return m_sceneTargets.getSwapchainExtent(); },
			.getSourceTexture = [this]() { return m_peerFrame.executor().getTextureRHIHandle(kPassOutputHandle); },
		}, m_peerUi.m_imguiHost, ImguiPass::OverlayCallbacks{
				.getGPUCullingStats = [this]() { return m_streams.getLastGPUCullingStats(); },
				.getRuntimeProfileSnapshot = [this]() { return m_peerFrame.getRuntimeProfileSnapshot(); },
			});

		m_sort.initTransparentVisibilityPatchResources(m_submission.getRHIDevice(), m_submission.getFrameResourceCount());
		initIndirectLightingResources();
		if (!m_peerGi.getDDGIConfig().usesHardwareProbes())
			m_radianceCacheFeature.globalSDFPass->initResources(m_submission.getRHIDevice(), frameSlotCount);
		m_peerGi.initDDGIResources();
		m_scene.visibility.reset(frameSlotCount);
		if (kEnableShippingVisibilitySort)
		{
			m_sort.initVisibilitySortResources(m_submission.getRHIDevice(), m_submission.getFrameResourceCount());
		}
		m_peerLighting.initLightingPipelines();
		initIndirectLightingPipelines();
		buildGraph(m_rays ? m_program.initialRayPath : RenderPath::raster);
    }

    void PipelineLifecycle::selectGraph(RenderPath path)
    {
        if (path != activePath || (path == RenderPath::pathTracing &&
		    activeReferenceGuides != m_policy.referenceDebugGuides)) buildGraph(path);
	}

	void PipelineLifecycle::buildGraph(RenderPath path)
	{
		if (!supportsPath(m_program.type, path) || (path == RenderPath::pathTracing && (!m_rays || !m_program.referenceRecorder || !m_peerGi.isIntroReferenceAvailable())))
			throw std::runtime_error("Requested renderer path is unavailable");
		const auto frameSlotCount = m_submission.getFrameResourceCount();
		m_plans.replace(&m_submission.getRHIDevice(), frameSlotCount, [&](PassExecutor& graph) {
			compose(graph, m_peerVisibility.m_visibilityFrame, path);

			m_data.presentation.schedule(graph, m_submission.getPresentation() != nullptr, m_peerUi.m_imguiHost.isInitialized());
			m_peerFrame.bindStaticPassResources(graph);
			graph.bindTexture({
				.handle = kPassDepthPyramidHandle,
				.rhiTexture = m_surfaceFeature.hiZDepthPyramid.getImageHandle(),
				.aspect = rhi::TextureAspect::color,
				.initialState = rhi::ResourceState::Undefined,
				.isSwapchain = false,
			});
			bindIndirectLightingPassResources(graph);
			compile(graph);
		});
		activePath = path;
		activeReferenceGuides = m_policy.referenceDebugGuides;
	}

	void PipelineLifecycle::shutdown(rhi::Surface& surface)
	{
		shutdownInternal(&surface);
	}

	void PipelineLifecycle::shutdownHeadless()
	{
		shutdownInternal(nullptr);
	}

	void PipelineLifecycle::shutdownInternal(rhi::Surface* surface)
	{
		VKDEMO_CPU_SCOPE("Renderer.Shutdown");

		if (m_submission.hasRHIDevice())
		{
			m_submission.waitForIdle();
		}
		m_peerLighting.shutdownLightingPipelines();
		shutdownIndirectLightingPipelines();
		if (kEnableShippingVisibilitySort)
		{
			m_sort.shutdownVisibilitySortResources(m_submission.getRHIDevice());
		}
		m_sort.shutdownTransparentVisibilityPatchResources(m_submission.getRHIDevice());
		shutdownIndirectLightingResources();
		if (m_peerGi.m_rtReference)
		{
			m_peerGi.m_rtReference->shutdownPTDebugQuadResources();
			m_peerGi.m_rtReference->shutdownIntroReferenceResources();
			m_peerGi.m_rtReference.reset();
		}
		m_radianceCacheFeature.sharcRenderer.shutdown(m_submission);
		m_policy.hybridTelemetry.shutdown(m_submission);
		m_peerGi.clearDDGIMeshSDF();
		m_peerGi.shutdownDDGIResources();
		if (m_submission.hasRHIDevice())
		{
			if (m_rays) m_rays->scene.shutdown(m_submission.getRHIDevice());
		}
		if (m_radianceCacheFeature.globalSDFPass != nullptr)
		{
			m_radianceCacheFeature.globalSDFPass->shutdownResources();
		}
			m_scene.visibility.clear();
				m_peerFrame.executor().clear();
				m_data.presentation.overlay.reset();
		m_data.presentation.present.reset();
		m_postProcessFeature.releasePasses();
		m_debugDrawFeature.releasePasses();
		m_surfaceFeature.releasePasses();
		m_reconstructionFeature.releasePasses();
		if (m_rays)
		{
			m_rays->passes.releasePasses();
			if (m_program.referenceRecorder) *m_program.referenceRecorder = {};
			m_debugDrawFeature.debugQuad.record = {};
		}
		m_radianceCacheFeature.releasePasses();
		m_screenSpaceFeature.releasePasses();
		m_lightingFeature.releasePasses();
		m_shadowFeature.releasePasses();
		m_geometryFeature.releasePasses();
		if (m_sort.m_visibilitySortPass != nullptr)
		{
			m_sort.m_visibilitySortPass.reset();
		}
		if (m_geometryFeature.enableExperimentalMeshletPath)
		{
			m_geometryFeature.meshletBuffer.deinit();
		}
		m_surfaceFeature.hiZDepthPyramid.shutdown();
		m_peerLighting.shutdownIBLResources();
		m_peerLighting.shutdownLightingResources();
		m_scene.registry.deinit();
		m_peerScene.m_sceneResources.detachImGuiRenderer();
		m_peerUi.m_imguiHost.shutdown();
		if (m_submission.hasRHIDevice())
		{
			rasterPipelines().destroy();
		}
		m_peerLighting.shutdownCSMShadowResources();
		LOGI("[RenderFeature] shutdown compilations=%llu registrations=%llu",
		     static_cast<unsigned long long>(m_peerFrame.executor().compilations()),
		     static_cast<unsigned long long>(m_peerFrame.executor().registrations()));
		m_plans.shutdownAfterDrain();
		if (surface != nullptr)
			m_submission.shutdown(*surface);
		else
			m_submission.shutdownHeadless();
		m_reconstructionFeature.history.shutdown();
		m_temporal.syncPostProcessTemporalBindings();
	}

	void FramePreparation::resetTemporalAndPersistentTextureStates()
	{
		m_reconstructionFeature.history.resetImages();
		m_temporal.syncPostProcessTemporalBindings();
	}

	void FramePreparation::bindStaticPassResources(PassExecutor& graph)
	{
		VKDEMO_CPU_SCOPE("Renderer.BindStaticPassResources");
		for (size_t gbufferIndex = 0; gbufferIndex < m_reconstructionFeature.history.gbufferResourceStates.size(); ++gbufferIndex)
		{
			m_reconstructionFeature.history.gbufferResourceStates[gbufferIndex].track(m_sceneTargets.getSceneGBufferImage(static_cast<uint32_t>(gbufferIndex)));
		}

		m_reconstructionFeature.history.sceneColorHdrResourceState.track(m_sceneTargets.getSceneColorHdrImage());
		m_reconstructionFeature.history.velocityResourceState.track(m_sceneTargets.getVelocityImage());
		m_reconstructionFeature.history.depthResourceState.track(m_sceneTargets.getSceneDepthImage(), rhi::ResourceState::Undefined);
		m_reconstructionFeature.history.csmResourceState.track(m_peerLighting.getCSMShadowResources().getCascadeImage());

		graph.bindBuffer({
			.handle = kPassVertexBufferHandle,
			.rhiBuffer = m_submission.getVertexBufferHandle(),
		});
		graph.bindTexture({
			.handle = kPassGBuffer0Handle,
			.rhiTexture = m_sceneTargets.getSceneGBufferImage(0),
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.gbufferResourceStates[0].state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassGBuffer1Handle,
			.rhiTexture = m_sceneTargets.getSceneGBufferImage(1),
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.gbufferResourceStates[1].state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassGBuffer2Handle,
			.rhiTexture = m_sceneTargets.getSceneGBufferImage(2),
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.gbufferResourceStates[2].state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassSceneDepthHandle,
			.rhiTexture = m_sceneTargets.getSceneDepthImage(),
			.aspect = sceneDepthTextureAspect(m_sceneTargets.getSceneDepthFormat()),
			.initialState = m_reconstructionFeature.history.depthResourceState.state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassShadowHandle,
			.rhiTexture = m_peerScene.m_sceneResources.getShadowMapImage(),
			.aspect = rhi::TextureAspect::depth,
			// After swapchain rebuild, cmdInitImageLayout initializes shadow map to GENERAL
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassCSMShadowHandle,
			.rhiTexture = m_peerLighting.getCSMShadowResources().getCascadeImage(),
			.aspect = rhi::TextureAspect::depth,
			// Stable CSM layers retain their contents across frames.
			.initialState = m_reconstructionFeature.history.csmResourceState.state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassDepthPyramidHandle,
			.rhiTexture = m_peerScene.m_sceneResources.getDepthPyramidImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		m_sceneTargets.outputState.track(m_sceneTargets.getOutputTextureImage());
		graph.bindTexture({
			.handle = kPassOutputHandle,
			.rhiTexture = m_sceneTargets.getOutputTextureImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = m_sceneTargets.outputState.state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassSceneColorHdrHandle,
			.rhiTexture = m_sceneTargets.getSceneColorHdrImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.sceneColorHdrResourceState.state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomHalfHandle,
			.rhiTexture = m_sceneTargets.getBloomHalfImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomQuarterHandle,
			.rhiTexture = m_sceneTargets.getBloomQuarterImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomEighthHandle,
			.rhiTexture = m_sceneTargets.getBloomEighthImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomSixteenthHandle,
			.rhiTexture = m_sceneTargets.getBloomSixteenthImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomThirtySecondHandle,
			.rhiTexture = m_sceneTargets.getBloomThirtySecondImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomUpsampleSixteenthHandle,
			.rhiTexture = m_sceneTargets.getBloomUpsampleSixteenthImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomUpsampleEighthHandle,
			.rhiTexture = m_sceneTargets.getBloomUpsampleEighthImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomUpsampleQuarterHandle,
			.rhiTexture = m_sceneTargets.getBloomUpsampleQuarterImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassBloomOutputHandle,
			.rhiTexture = m_sceneTargets.getBloomOutputImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassVelocityHandle,
			.rhiTexture = m_sceneTargets.getVelocityImage(),
			.aspect = rhi::TextureAspect::color,
			.initialState = m_reconstructionFeature.history.velocityResourceState.state,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassSceneColorHistoryReadHandle,
			.rhiTexture = m_sceneTargets.getSceneColorHistoryImage(1),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
		graph.bindTexture({
			.handle = kPassSceneColorHistoryWriteHandle,
			.rhiTexture = m_sceneTargets.getSceneColorHistoryImage(0),
			.aspect = rhi::TextureAspect::color,
			.initialState = rhi::ResourceState::General,
			.isSwapchain = false,
		});
	}

	void PipelineLifecycle::resize(rhi::Extent2D size)
	{
		VKDEMO_CPU_SCOPE("Renderer.Resize");
		const rhi::Extent2D previousSceneExtent = m_sceneTargets.getSceneExtent();
		m_submission.resize(size);
		const bool sceneResourcesRecreated =
			m_reconstructionFeature.history.sceneColorHistoryStates[0].texture != m_sceneTargets.getSceneColorHistoryImage(0)
			|| m_sceneTargets.getSceneExtent().width != previousSceneExtent.width
			|| m_sceneTargets.getSceneExtent().height != previousSceneExtent.height;
		if (sceneResourcesRecreated)
		{
			m_peerFrame.resetTemporalAndPersistentTextureStates();
		}
			m_surfaceFeature.hiZDepthPyramid.resize(m_sceneTargets.getSceneExtent());
			resizeIndirectLightingResources();
			if (m_peerGi.m_rtReference && m_peerGi.m_rtReference->m_ptDebugQuadConfig.enabled)
			{
				(void)m_peerGi.m_rtReference->ensurePTDebugQuadTarget(m_sceneTargets.getDisplayExtent(), [this] { m_peerScene.waitForIdle(); });
			}
		// Recompose size-dependent feature imports with the new target extent.
		buildGraph(activePath);
		m_screenSpaceFeature.bind(m_deviceState.getCurrentFrameIndexHint(), m_policy.substituteCounters, m_policy.rtSchedule);
		m_peerFrame.syncShadowAtlasPassBindings(m_deviceState.getCurrentFrameIndexHint());
		m_temporal.syncPostProcessPassBindings(m_deviceState.getCurrentFrameIndexHint());
		// Size-dependent temporal images were recreated; their contents and the
		// previous Hi-Z camera relation are no longer valid across the resize.
		if (sceneResourcesRecreated)
		{
			m_reconstructionFeature.history.frame.hiZCameraHistoryValid = false;
			if (std::getenv("MGIP_RTGI_HISTORY_TRACE") != nullptr)
			{
				std::fprintf(stderr, "[HistoryReset] reason=extent temporal=%llu old=%ux%u new=%ux%u taa_valid=%u surface_valid=%u\n",
					static_cast<unsigned long long>(m_reconstructionFeature.history.frame.temporalFrameCounter), previousSceneExtent.width,
					previousSceneExtent.height, m_sceneTargets.getSceneExtent().width, m_sceneTargets.getSceneExtent().height,
					m_reconstructionFeature.history.frame.taaHistoryValid ? 1u : 0u, m_reconstructionFeature.history.surface.isValid() ? 1u : 0u);
			}
		}
	}

	void VisibilitySetup::invalidateSortedBootstrapStates()
	{
		m_scene.visibility.bootstrap.invalidateAllSorted();
	}

	void VisibilitySetup::invalidateSortedBootstrapState(uint32_t frameIndex)
	{
		m_scene.visibility.bootstrap.invalidateSorted(frameIndex);
	}

	void VisibilitySetup::recordSortedBootstrapState(uint32_t frameIndex, uint32_t opaqueCapacity,
	                                                   uint32_t alphaCapacity)
	{
		const uint32_t frameSlotCount = m_submission.getFrameResourceCount();
		ASSERT(frameSlotCount > 0u && frameIndex < frameSlotCount,
		       "Sorted bootstrap state must target the authoritative frame ring");
		if (frameSlotCount == 0u || frameIndex >= frameSlotCount)
		{
			return;
		}
		m_scene.visibility.bootstrap.ensureSlots(frameSlotCount);
		m_scene.visibility.bootstrap.recordSorted(frameIndex, opaqueCapacity, alphaCapacity,
		                                             m_scene.topology);
	}


	void VisibilitySetup::invalidateRawCullingBootstrapStates()
	{
		m_scene.visibility.bootstrap.invalidateAllRaw();
	}

	void VisibilitySetup::invalidateRawCullingBootstrapState(uint32_t frameIndex)
	{
		m_scene.visibility.bootstrap.invalidateRaw(frameIndex);
	}

	void VisibilitySetup::recordRawCullingBootstrapState(uint32_t frameIndex, uint32_t objectCount)
	{
		const uint32_t frameSlotCount = m_submission.getFrameResourceCount();
		ASSERT(frameSlotCount > 0u && frameIndex < frameSlotCount,
		       "Raw culling bootstrap state must target the authoritative frame ring");
		if (frameSlotCount == 0u || frameIndex >= frameSlotCount)
		{
			return;
		}
		if (objectCount == 0u)
		{
			invalidateRawCullingBootstrapState(frameIndex);
			return;
		}
		m_scene.visibility.bootstrap.ensureSlots(frameSlotCount);
		m_scene.visibility.bootstrap.recordRaw(frameIndex, objectCount, m_scene.topology);
	}


	void VisibilitySetup::publishVisibilityFrame(uint32_t frameIndex)
	{
		// A301/A314: one snapshot per frame so the culling pass stops reading its
		// pipeline, tables, ring buffers and object counts back off the renderer.
		m_visibilityFrame.cullingPipeline = m_geometryFeature.pipelines.getGPUCullingPipelineHandle();
		m_visibilityFrame.cullingArgumentTable = m_streams.getGPUCullingArgumentTable(frameIndex);
		m_visibilityFrame.indirectBuffer = m_streams.getGPUCullingIndirectBufferRHIHandle(frameIndex);
		m_visibilityFrame.drawCountBuffer = m_streams.getGPUCullingDrawCountBufferRHIHandle(frameIndex);
		m_visibilityFrame.statsBuffer = m_streams.getGPUCullingStatsBufferRHIHandle(frameIndex);
		m_visibilityFrame.statsStaging = m_streams.getGPUCullingStatsStagingHandle(frameIndex);
		m_visibilityFrame.resultBuffer = m_streams.getGPUCullingResultBufferRHIHandle(frameIndex);
		m_visibilityFrame.resultStaging = m_streams.getGPUCullingResultStagingHandle(frameIndex);
		m_visibilityFrame.drawCountStaging = m_streams.getGPUCullingDrawCountStagingHandle(frameIndex);
		m_visibilityFrame.indirectBufferRHI = m_streams.getGPUCullingIndirectBufferRHIHandle(frameIndex);
		m_visibilityFrame.drawCountBufferRHI = m_streams.getGPUCullingDrawCountBufferRHIHandle(frameIndex);
		m_visibilityFrame.resultBufferAddress = m_streams.getGPUCullingResultBufferAddress(frameIndex);
		m_visibilityFrame.debugPipeline = m_debugDrawFeature.pipelines.getGPUCullingDebugPipelineHandle();
		m_visibilityFrame.indirectCommandStride = m_streams.getGPUCullingIndirectCommandStride();
		m_visibilityFrame.cullingObjectCount = m_streams.getGPUCullingObjectCount(frameIndex);
		if (!m_submission.getRHIDevice().queryCapabilities().indirect.supports(m_visibilityFrame.cullingObjectCount, true))
			throw std::runtime_error("Culling stream exceeds the indexed indirect draw limit");
		m_visibilityFrame.objectCount = getSafePersistentObjectCount();
		// Lifecycle observability (M02-107): republishing a slot whose previous submission
		// already retired is a reuse; every publication ages the last readback by one frame.
		// A ring depth change resets the bookkeeping, otherwise the first publication of a
		// resized ring would be counted as a reuse.
		const uint32_t ringDepth = m_submission.getFrameResourceCount();
		if (m_scene.visibility.publicationSeen.size() != ringDepth)
		{
			m_scene.visibility.publicationSeen.assign(ringDepth, false);
		}
		if (frameIndex < m_scene.visibility.publicationSeen.size())
		{
			if (m_scene.visibility.publicationSeen[frameIndex])
			{
				++m_streams.getVisibilityDiagnostics().slotReuse;
			}
			m_scene.visibility.publicationSeen[frameIndex] = true;
		}
		++m_streams.getVisibilityDiagnostics().readbackAgeFrames;
		// Readback metadata for this slot is complete: prepareFrameResources() already
		// waited for the submission that owned the slot.
		m_visibilityFrame.previousResultCount = m_streams.getGPUCullingResultCount(frameIndex);
	}

	uint32_t VisibilitySetup::getSafePersistentObjectCount() const
	{
		uint32_t safeCount = m_visibilityInputs.objectCount;
		const bool meshletCullStreamActive =
			m_geometryFeature.enableExperimentalMeshletPath && m_geometryFeature.meshletBuffer.getMeshletCount() > 0u
			&& (m_visibilityInputs.gpuCullObjectBuffer == m_geometryFeature.meshletBuffer.getMeshletCullObjectBuffer()
                || (m_geometryFeature.streamed && m_visibilityInputs.gpuCullObjectBuffer==m_geometryFeature.streamed.cull));
		if (!meshletCullStreamActive && m_data.m_sceneView.drawMeshHandleCount > 0u)
		{
			safeCount = std::min(safeCount, m_data.m_sceneView.drawMeshHandleCount);
		}
		else if (!meshletCullStreamActive && m_data.m_sceneView.meshHandleCount > 0u)
		{
			safeCount = std::min(safeCount, m_data.m_sceneView.meshHandleCount);
		}
		if (m_visibilityInputs.overlayObjectCount > 0u)
		{
			safeCount = std::min(safeCount, m_visibilityInputs.overlayObjectCount);
		}
		safeCount = std::min(safeCount, kMaxReasonableObjectCount);
		return safeCount;
	}

	void VisibilitySetup::recordDepthPrepassVisibilitySource(bool usedPreviousFrameIndirect,
	                                                           bool usedSortedBootstrap,
	                                                           uint32_t previousObjectCount,
	                                                           uint32_t opaqueMaxDrawCount,
	                                                           uint32_t alphaMaxDrawCount)
	{
		m_data.m_runtimeStats.visibilityDiagnostics.depthUsesPreviousFrameIndirect = usedPreviousFrameIndirect;
		m_data.m_runtimeStats.visibilityDiagnostics.depthUsesSortedBootstrap = usedSortedBootstrap;
		m_data.m_runtimeStats.visibilityDiagnostics.previousGPUCullingObjectCount = previousObjectCount;
		m_data.m_runtimeStats.visibilityDiagnostics.sameFrameOpaqueCapacity =
			std::max(m_data.m_runtimeStats.visibilityDiagnostics.sameFrameOpaqueCapacity, opaqueMaxDrawCount);
		m_data.m_runtimeStats.visibilityDiagnostics.sameFrameAlphaCapacity =
			std::max(m_data.m_runtimeStats.visibilityDiagnostics.sameFrameAlphaCapacity, alphaMaxDrawCount);
	}


	void VisibilitySetup::recordGBufferRawVisibilitySource(bool usedRawCullingStream, uint32_t objectCount)
	{
		m_data.m_runtimeStats.visibilityDiagnostics.gbufferUsesRawCullingStream = usedRawCullingStream;
		if (usedRawCullingStream)
		{
			m_data.m_runtimeStats.visibilityDiagnostics.sameFrameOpaqueCapacity = objectCount;
			m_data.m_runtimeStats.visibilityDiagnostics.sameFrameAlphaCapacity = objectCount;
		}
	}

	void VisibilitySetup::recordForwardVisibilityPatch(bool patched,
	                                                     uint32_t transparentCapacity,
	                                                     uint32_t)
	{
		m_data.m_runtimeStats.visibilityDiagnostics.transparentPatchDispatched = patched;
		m_data.m_runtimeStats.visibilityDiagnostics.sameFrameTransparentCapacity = patched ? transparentCapacity : 0u;
		m_data.m_runtimeStats.visibilityDiagnostics.transparentCapacityOverflow =
			transparentCapacity > m_data.m_runtimeStats.visibilityDiagnostics.maxMobileTransparentDraws;
	}

	void FramePreparation::syncDepthPrepassBindings(uint32_t frameIndex)
	{
		if (m_surfaceFeature.depthPrepass == nullptr)
		{
			return;
		}
		const uint32_t frameSlotCount = m_submission.getFrameResourceCount();
		const bool validFrameIndex = frameSlotCount > 0u && frameIndex < frameSlotCount;
		const std::span<const uint32_t> opaqueDrawIndices = m_peerScene.getOpaqueDrawIndices();
		const std::span<const uint32_t> alphaTestDrawIndices = m_peerScene.getAlphaTestDrawIndices();
		MeshPool& meshPool = m_peerScene.getMeshPool();
		bool hasRepresentativeMesh = false;
		for (uint32_t drawIndex : opaqueDrawIndices)
		{
			MeshHandle meshHandle = kNullMeshHandle;
			if (m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle) && meshPool.tryGet(meshHandle) != nullptr)
			{
				hasRepresentativeMesh = true;
				break;
			}
		}
		if (!hasRepresentativeMesh)
		{
			for (uint32_t drawIndex : alphaTestDrawIndices)
			{
				MeshHandle meshHandle = kNullMeshHandle;
				if (m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle) && meshPool.tryGet(meshHandle) != nullptr)
				{
					hasRepresentativeMesh = true;
					break;
				}
			}
		}
		const rhi::BufferHandle vertexBuffer = m_geometryFeature.streamed ? m_geometryFeature.streamed.arena
            : meshPool.getSharedVertexBufferRHIHandle();
		const rhi::BufferHandle indexBuffer = m_geometryFeature.streamed ? m_geometryFeature.streamed.arena
            : m_peerScene.isMeshletRenderingActive()
			? m_geometryFeature.meshletBuffer.getMeshletIndexBufferRHIHandle()
			: meshPool.getSharedIndexBufferRHIHandle();


		m_surfaceFeature.bindDepth(DepthPrepassView{
			.visibilityResources = &m_scene.visibility,
			.frameSlotCount = frameSlotCount,
			.sceneTopologyVersion = m_scene.topology,
			.previousRawIndirectBuffer = validFrameIndex
				? m_streams.getPreviousGPUCullingIndirectBufferRHIHandle(frameIndex)
				: rhi::BufferHandle{},
			.previousRawCountBuffer = validFrameIndex
				? m_streams.getPreviousGPUCullingDrawCountBufferRHIHandle(frameIndex)
				: rhi::BufferHandle{},
			.previousSortedIndirectBuffer = validFrameIndex
				? m_peerVisibility.getPreviousPersistentIndirectStreamBufferRHIHandle(frameIndex)
				: rhi::BufferHandle{},
			.mdiDrawArgumentTable = m_streams.getDepthMDIDrawArgumentTable(frameIndex),
			.vertexBuffer = vertexBuffer,
			.indexBuffer = indexBuffer,
			.hasRepresentativeMesh = hasRepresentativeMesh,
			.opaquePipeline = m_surfaceFeature.pipelines.getDepthPrepassOpaquePipelineHandle(),
			.alphaTestPipeline = m_surfaceFeature.pipelines.getDepthPrepassAlphaTestPipelineHandle(),
			.opaqueMDIPipeline = m_surfaceFeature.pipelines.getDepthPrepassOpaqueMDIPipelineHandle(),
			.alphaTestMDIPipeline = m_surfaceFeature.pipelines.getDepthPrepassAlphaTestMDIPipelineHandle(),
		});
	}

	void FramePreparation::syncGBufferPassBindings(uint32_t frameIndex)
	{
		if (m_surfaceFeature.gbufferPass == nullptr)
		{
			return;
		}
		const std::span<const uint32_t> opaqueDrawIndices = m_peerScene.getOpaqueDrawIndices();
		const std::span<const uint32_t> alphaTestDrawIndices = m_peerScene.getAlphaTestDrawIndices();
		MeshPool& meshPool = m_peerScene.getMeshPool();
		bool hasRepresentativeMesh = false;
		for (uint32_t drawIndex : opaqueDrawIndices)
		{
			MeshHandle meshHandle = kNullMeshHandle;
			if (m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle) && meshPool.tryGet(meshHandle) != nullptr)
			{
				hasRepresentativeMesh = true;
				break;
			}
		}
		if (!hasRepresentativeMesh)
		{
			for (uint32_t drawIndex : alphaTestDrawIndices)
			{
				MeshHandle meshHandle = kNullMeshHandle;
				if (m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle) && meshPool.tryGet(meshHandle) != nullptr)
				{
					hasRepresentativeMesh = true;
					break;
				}
			}
		}
		const rhi::BufferHandle vertexBuffer = m_geometryFeature.streamed ? m_geometryFeature.streamed.arena
            : meshPool.getSharedVertexBufferRHIHandle();
		const rhi::BufferHandle indexBuffer = m_geometryFeature.streamed ? m_geometryFeature.streamed.arena
            : m_peerScene.isMeshletRenderingActive()
			? m_geometryFeature.meshletBuffer.getMeshletIndexBufferRHIHandle()
			: meshPool.getSharedIndexBufferRHIHandle();


		m_surfaceFeature.bindGBuffer(GBufferPassView{
			.mdiDrawArgumentTable = m_streams.getGBufferMDIDrawArgumentTable(frameIndex),
			.vertexBuffer = vertexBuffer,
			.indexBuffer = indexBuffer,
			.hasRepresentativeMesh = hasRepresentativeMesh,
			.opaquePipeline = m_surfaceFeature.pipelines.getGBufferOpaquePipelineHandle(),
			.alphaTestPipeline = m_surfaceFeature.pipelines.getGBufferAlphaTestPipelineHandle(),
			.opaqueMDIPipeline = m_surfaceFeature.pipelines.getGBufferOpaqueMDIPipelineHandle(),
			.alphaTestMDIPipeline = m_surfaceFeature.pipelines.getGBufferAlphaTestMDIPipelineHandle(),
#ifdef DEMO_FRONTIER_VB2
            .visibilityDevice = m_surfaceFeature.frontierVisibilityEnabled ? &m_submission.getRHIDevice() : nullptr,
            .hardwareSurfaceDevice = m_surfaceFeature.frontierHardwareSurface &&
                m_submission.getRHIDevice().getBackendInfo().type==rhi::BackendType::metal ?
                &m_submission.getRHIDevice() : nullptr,
            .stableRaster = m_surfaceFeature.frontierStableRaster &&
                m_submission.getRHIDevice().getBackendInfo().type==rhi::BackendType::metal,
            .maxTrianglesPerCommand = m_peerScene.isMeshletRenderingActive()
                ? m_geometryFeature.meshletBuffer.maxTriangleCount() : meshPool.maxTriangleCount(),
            .materialLayout = m_surfaceFeature.pipelines.gbufferArgumentLayouts[0],
            .colors = m_sceneTargets.getGBufferFormats(),
            .depth = m_sceneTargets.getSceneDepthFormat(),
            .drawData = m_streams.getGBufferMDIDrawData(frameIndex),
#endif
		});
	}

	void FramePreparation::syncCSMShadowPassBindings(uint32_t frameIndex)
	{
		if (m_shadowFeature.csmShadowPass == nullptr)
		{
			return;
		}
		CSMShadowPassView view{
			.csmResources = &m_peerLighting.getCSMShadowResources(),
			.opaquePipeline = m_shadowFeature.pipelines.getCSMShadowOpaquePipelineHandle(),
			.alphaTestPipeline = m_peerLighting.getCSMShadowPipelineHandle(),
			.cullingPipeline = m_shadowFeature.pipelines.getShadowCullingPipelineHandle(),
			.cullingArgumentTable = m_streams.getShadowCullingArgumentTable(frameIndex),
			.shadowIndirectBuffer = m_streams.getShadowCullingIndirectBufferRHIHandle(frameIndex),
			.shadowPackedVertexBuffer = m_shadowFeature.shadowPackedVertexBufferRHI,
			.shadowPackedIndexBuffer = m_shadowFeature.shadowPackedIndexBufferRHI,
			.shadowIndirectCapacity = m_streams.getShadowCullingMeshCapacity(frameIndex),
			.substituteCounters = &m_policy.substituteCounters,
		};
		for (uint32_t cascadeIndex = 0; cascadeIndex < kMaxCSMCascadeCount; ++cascadeIndex)
		{
			view.cascadeViews[cascadeIndex] = m_peerLighting.getCSMCascadeViewHandle(cascadeIndex);
			view.cascadeDrawArgumentTables[cascadeIndex] = m_streams.getCSMShadowMDIDrawArgumentTable(frameIndex, cascadeIndex);
		}
		m_shadowFeature.csmShadowPass->computeSource = m_shadowFeature.shadowAtlasPass.get();
        m_shadowFeature.bindCascades(view);
	}

	void FramePreparation::syncShadowAtlasPassBindings(uint32_t frameIndex)
	{
#ifdef DEMO_FRONTIER_VB2
        if (auto& pass = m_shadowFeature.shadowAtlasPass)
        {
            pass->visibilityDevice = m_surfaceFeature.frontierVisibilityEnabled ? &m_submission.getRHIDevice() : nullptr;
            m_shadowFeature.shadowAtlasTileSize = pass->visibilityDevice
                ? std::min(1024u,m_shadowFeature.csmShadowResources.getCascadeResolution()) : 512u;
            pass->materialLayout = m_surfaceFeature.pipelines.gbufferArgumentLayouts[0];
            if (pass->visibilityDevice) pass->shadowData = m_streams.shadowInputs(frameIndex);
        }
#endif
        m_shadowFeature.bindAtlas(m_streams.getCSMShadowMDIDrawArgumentTable(frameIndex, 0),
			m_policy.substituteCounters);
	}

	void FramePreparation::syncForwardPassBindings(uint32_t frameIndex)
	{
		if (m_surfaceFeature.forwardPass == nullptr)
		{
			return;
		}
		const std::span<const uint32_t> opaqueDrawIndices = m_peerScene.getOpaqueDrawIndices();
		const std::span<const uint32_t> alphaDrawIndices = m_peerScene.getAlphaTestDrawIndices();
		const std::span<const uint32_t> transparentDrawIndices = m_peerScene.getTransparentDrawIndices();
		MeshPool& meshPool = m_peerScene.getMeshPool();
		bool hasRepresentativeMesh = false;
		for (uint32_t drawIndex : transparentDrawIndices)
		{
			MeshHandle meshHandle = kNullMeshHandle;
			if (m_peerScene.tryGetMeshHandleForDrawIndex(drawIndex, meshHandle) && meshPool.tryGet(meshHandle) != nullptr)
			{
				hasRepresentativeMesh = true;
				break;
			}
		}
		const rhi::BufferHandle vertexBuffer = m_geometryFeature.streamed ? m_geometryFeature.streamed.arena
            : meshPool.getSharedVertexBufferRHIHandle();
		const rhi::BufferHandle indexBuffer = m_geometryFeature.streamed ? m_geometryFeature.streamed.arena
            : m_peerScene.isMeshletRenderingActive()
			? m_geometryFeature.meshletBuffer.getMeshletIndexBufferRHIHandle()
			: meshPool.getSharedIndexBufferRHIHandle();
		m_surfaceFeature.bindForward(ForwardDrawView{
			.pipeline = m_surfaceFeature.pipelines.getForwardMDIPipelineHandle(),
			.drawArgumentTable = m_streams.getMDIDrawArgumentTable(frameIndex),
			.persistentIndirectBuffer = m_streams.getPersistentIndirectStreamBufferRHIHandle(frameIndex),
			.vertexBuffer = vertexBuffer,
			.indexBuffer = indexBuffer,
			.opaqueCapacity = static_cast<uint32_t>(opaqueDrawIndices.size()),
			.alphaCapacity = static_cast<uint32_t>(alphaDrawIndices.size()),
			.transparentCapacity = static_cast<uint32_t>(transparentDrawIndices.size()),
			.hasRepresentativeMesh = hasRepresentativeMesh,
		});
	}

	void FramePreparation::markTAAResolveHistoryWrittenThisFrame()
	{
		m_reconstructionFeature.history.frame.taaHistoryWrittenThisFrame = true;
		m_temporal.syncPostProcessTemporalBindings();
	}

	void IndirectLighting::syncGlobalSDFPassBindings()
	{
		syncGlobalSDFPassBindings({
			.ddgiProbeDataPathEnabled = isDDGIProbeDataPathEnabled(),
			.flaxStyleDDGIRequested = isFlaxStyleDDGIRequested(),
		});
	}

	void IndirectLighting::syncDDGIDebugPassBindings()
	{
		syncDDGIDebugPassBindings({
			.flaxStyleDDGIRequested = isFlaxStyleDDGIRequested(),
			.ddgiProbeDataPathEnabled = isDDGIProbeDataPathEnabled(),
		});
	}

	void IndirectLighting::syncSHaRCResolvePassBindings()
	{
		syncSHaRCResolvePassBindings({
			.active = isSHaRCActive(),
			.pairViewRequested = sharcPairViewRequested(),
		});
	}

	void IndirectLighting::syncRTGITracePassBindings(uint32_t frameIndex)
	{
		syncRTGITracePassBindings({
			.instanceBuffer = getRTGIInstanceBuffer(),
			.geometryVertexArena = getRTGeometryVertexArena(),
			.geometryIndexArena = getRTGeometryIndexArena(),
			.pointLightBuffer = m_peerLighting.getRTGIPointLightBuffer(frameIndex),
			.spotLightBuffer = m_peerLighting.getRTGISpotLightBuffer(frameIndex),
			.linearRepeatSampler = m_data.m_linearRepeatSamplerHandle,
			.activePointLightCount = m_peerLighting.getActivePointLightCount(),
			.taaHistoryWrittenThisFrame = m_reconstructionFeature.history.frame.taaHistoryWrittenThisFrame,
			.sharcActive = isSHaRCActive(),
			.sharcPairViewRequested = sharcPairViewRequested(),
		});
	}

	void IndirectLighting::syncSHaRCUpdatePassBindings(uint32_t frameIndex)
	{
		syncSHaRCUpdatePassBindings({
			.linearRepeatSampler = m_data.m_linearRepeatSamplerHandle,
			.pointLightBuffer = m_peerLighting.getRTGIPointLightBuffer(frameIndex),
			.spotLightBuffer = m_peerLighting.getRTGISpotLightBuffer(frameIndex),
			.emissiveLightBuffer = m_peerLighting.getEmissiveLightBuffer(),
			.emissiveLightCount = m_peerLighting.getEmissiveLightCount(),
			.activePointLightCount = m_peerLighting.getActivePointLightCount(),
			.sharcActive = isSHaRCActive(),
			.furnaceEnabled = isRTGIFurnaceEnabled(),
			.furnaceNormalMode = isRTGIFurnaceNormalMode(),
		});
	}

	void IndirectLighting::syncFlaxDDGIPassBindings()
	{
		syncFlaxDDGIPassBindings({
			.iblEnvironmentIntensity = m_peerLighting.getIBLEnvironmentIntensityForFlax(),
			.iblEnvironmentEnabled = m_peerLighting.isIBLEnvironmentEnabledForFlax(),
		});
	}

	void FramePreparation::refreshPassBindings(uint32_t frameIndex)
	{
		m_passBindings.cameraArgumentTable = m_tables.getCameraArgumentTable(frameIndex);
		m_passBindings.drawArgumentTable = m_tables.getDrawArgumentTable(frameIndex);
		m_passBindings.materialArgumentTable = m_assets.getGraphicsMaterialArgumentTable();
		m_passBindings.lightingSceneArgumentTable = m_peerLighting.getLightingSceneArgumentTable(frameIndex);
		m_passBindings.lightingOpaqueInputArgumentTable = m_peerLighting.getLightingOpaqueInputArgumentTable(frameIndex);
		m_passBindings.sceneExtent = m_sceneTargets.getSceneExtent();
		m_passBindings.displayExtent = m_sceneTargets.getDisplayExtent();
		m_passBindings.screenColorDepthTargets = getScreenColorDepthTargets();
		m_passBindings.temporalFrameCounter = m_reconstructionFeature.history.frame.temporalFrameCounter;
		syncDepthPrepassBindings(frameIndex);
		m_sort.bind(frameIndex);
		syncGBufferPassBindings(frameIndex);
		m_lightingFeature.bindClusters(frameIndex);
		syncCSMShadowPassBindings(frameIndex);
		syncShadowAtlasPassBindings(frameIndex);
		syncForwardPassBindings(frameIndex);
		m_screenSpaceFeature.bind(frameIndex, m_policy.substituteCounters, m_policy.rtSchedule);
		m_temporal.syncPostProcessPassBindings(frameIndex);
		m_peerGi.syncGlobalSDFPassBindings();
		m_peerGi.syncDDGIDebugPassBindings();
		m_peerGi.syncSHaRCResolvePassBindings();
		m_peerGi.syncSHaRCUpdatePassBindings(frameIndex);
		m_peerGi.syncRTGITracePassBindings(frameIndex);
		m_peerGi.syncRTGIDenoisePassBindings();
		m_peerGi.syncFlaxDDGIPassBindings();
	}

	void FramePreparation::updateOwnershipDiagnostics(uint32_t frameIndex,
	                                                   uint32_t safeObjectCount)
	{
		const bool hasSceneAttachments = !m_data.m_frameTargets.surface.sceneDepthImage.isNull()
			&& !m_data.m_frameTargets.surface.sceneDepthView.isNull()
			&& !m_data.m_frameTargets.surface.outputImage.isNull()
			&& !m_data.m_frameTargets.surface.outputView.isNull()
			&& !m_data.m_frameTargets.surface.sceneColorHdrImage.isNull()
			&& !m_data.m_frameTargets.surface.sceneColorHdrView.isNull()
			&& !m_data.m_frameTargets.surface.gbufferImages[0].isNull()
			&& !m_data.m_frameTargets.surface.gbufferViews[0].isNull();
		const bool hasLightingResources = !m_lightingFeature.lightHdrPipeline.isNull()
			&& frameIndex < m_lightingFeature.lightingInputArgumentTables.size()
			&& !m_lightingFeature.lightingInputArgumentTables[frameIndex].isNull();
		const bool hasShadowResources = !m_peerLighting.getCSMShadowPipelineHandle().isNull()
			&& !m_peerLighting.getCSMShadowResources().getCascadeImage().isNull();
		const bool hasMaterialDescriptors = !m_assets.getGraphicsMaterialArgumentTable().isNull();
		updateResourceOwnership(m_data.m_runtimeStats, {
			.currentCount = m_streams.getGPUCullingObjectCount(frameIndex),
			.safeCount = safeObjectCount,
			.passCount = executor().getPassCount(),
			.hasSceneAttachments = hasSceneAttachments,
			.hasLightingResources = hasLightingResources,
			.hasShadowResources = hasShadowResources,
			.hasMaterialDescriptors = hasMaterialDescriptors,
			.persistent = m_peerVisibility.m_visibilityInputs.usePersistentCullingObjects,
			.depthPyramid = m_surfaceFeature.hiZDepthPyramid.isValid(),
			.depthPass = m_surfaceFeature.depthPrepass != nullptr,
			.sortPass = m_sort.m_visibilitySortPass != nullptr,
			.skybox = m_lightingFeature.skyboxPass != nullptr,
			.velocity = m_surfaceFeature.velocityPass != nullptr,
			.taa = m_reconstructionFeature.taaResolvePass != nullptr,
			.prefilter = m_postProcessFeature.bloomPrefilterPass != nullptr,
			.downsample = m_postProcessFeature.bloomDownsamplePass != nullptr,
			.finalColor = m_postProcessFeature.finalColorPass != nullptr,
		});
	}

	void VisibilitySetup::updateTransparentVisibilityPatchArgumentTable(
		uint32_t frameIndex,
		rhi::BufferHandle sortKeyBuffer,
		rhi::BufferHandle sortValueBuffer,
		rhi::BufferHandle sourceIndirectBuffer,
		rhi::BufferHandle targetIndirectBuffer)
	{
		if (frameIndex >= m_sort.m_transparentVisibilityPatchFrames.size())
		{
			return;
		}

		VisibilitySortFeature::TransparentVisibilityFrameResources& frameResources = m_sort.m_transparentVisibilityPatchFrames[frameIndex];
		const uint32_t descriptorSetIndex =
			targetIndirectBuffer == m_streams.getPersistentIndirectStreamBufferRHIHandle(frameIndex)
				? 1u : 0u;
		if (frameResources.argumentTables[descriptorSetIndex].isNull() || sortKeyBuffer.isNull()
			|| sortValueBuffer.isNull() || sourceIndirectBuffer.isNull() || targetIndirectBuffer.isNull()
			|| frameResources.prefixBuffers[0].isNull() || frameResources.prefixBuffers[1].isNull())
		{
			return;
		}

		if (frameResources.boundSortKeyHandles[descriptorSetIndex] == sortKeyBuffer
			&& frameResources.boundSortValueHandles[descriptorSetIndex] == sortValueBuffer
			&& frameResources.boundSourceIndirectHandles[descriptorSetIndex] == sourceIndirectBuffer
			&& frameResources.boundTargetIndirectHandles[descriptorSetIndex] == targetIndirectBuffer
			&& frameResources.boundPrefixAHandles[descriptorSetIndex] == frameResources.prefixBuffers[0]
			&& frameResources.boundPrefixBHandles[descriptorSetIndex] == frameResources.prefixBuffers[1])
		{
			return;
		}

		frameResources.sourceIndirectBufferHandles[descriptorSetIndex] = sourceIndirectBuffer;
		frameResources.targetIndirectBufferHandles[descriptorSetIndex] = targetIndirectBuffer;
		const std::array<rhi::ArgumentWrite, 6> writes{
			{
				rhi::ArgumentWrite{
					.binding = 0, .type = rhi::ArgumentType::storageBuffer, .buffer = sortKeyBuffer
				},
				rhi::ArgumentWrite{
					.binding = 1, .type = rhi::ArgumentType::storageBuffer, .buffer = sortValueBuffer
				},
				rhi::ArgumentWrite{
					.binding = 2, .type = rhi::ArgumentType::storageBuffer, .buffer = sourceIndirectBuffer
				},
				rhi::ArgumentWrite{
					.binding = 3, .type = rhi::ArgumentType::storageBuffer, .buffer = targetIndirectBuffer
				},
				rhi::ArgumentWrite{
					.binding = 4, .type = rhi::ArgumentType::storageBuffer,
					.buffer = frameResources.prefixBuffers[0]
				},
				rhi::ArgumentWrite{
					.binding = 5, .type = rhi::ArgumentType::storageBuffer,
					.buffer = frameResources.prefixBuffers[1]
				},
			}
		};
		m_deviceState.updateArgumentTable(frameResources.argumentTables[descriptorSetIndex], writes.data(),
		                               static_cast<uint32_t>(writes.size()));
		frameResources.boundSortKeyHandles[descriptorSetIndex] = sortKeyBuffer;
		frameResources.boundSortValueHandles[descriptorSetIndex] = sortValueBuffer;
		frameResources.boundSourceIndirectHandles[descriptorSetIndex] = sourceIndirectBuffer;
		frameResources.boundTargetIndirectHandles[descriptorSetIndex] = targetIndirectBuffer;
		frameResources.boundPrefixAHandles[descriptorSetIndex] = frameResources.prefixBuffers[0];
		frameResources.boundPrefixBHandles[descriptorSetIndex] = frameResources.prefixBuffers[1];
	}

	uint32_t VisibilitySetup::getPreviousFrameIndex(uint32_t frameIndex) const
	{
		const uint32_t frameCount = m_submission.getFrameResourceCount();
		ASSERT(frameCount > 0u && frameIndex < frameCount,
		       "Previous frame lookup must use an index in the authoritative frame ring");
		if (frameCount == 0u || frameIndex >= frameCount)
		{
			return 0u;
		}
		return (frameIndex + frameCount - 1u) % frameCount;
	}

	bool VisibilitySetup::prepareAndDispatchVisibilityPatch(rhi::CommandBuffer& cmdBuffer,
	                                                          uint32_t frameIndex,
	                                                          rhi::BufferHandle targetIndirectBuffer,
	                                                          uint32_t categoryValue,
	                                                          uint32_t outputOffset,
	                                                          uint32_t outputCapacity)
	{
		if (frameIndex >= m_sort.m_transparentVisibilityPatchFrames.size()
			|| frameIndex >= m_sort.m_visibilitySortFrames.size()
			|| m_sort.m_transparentVisibilityPatchPipelineHandle.isNull()
			|| targetIndirectBuffer.isNull())
		{
			return false;
		}

		const VisibilitySortFeature::VisibilitySortFrameResources& sortResources = m_sort.m_visibilitySortFrames[frameIndex];
		if (sortResources.activeElementCount == 0 || sortResources.valueBuffer.isNull())
		{
			return false;
		}

		const rhi::BufferHandle sourceIndirectBuffer = m_streams.getGPUCullingIndirectBufferRHIHandle(frameIndex);
		if (sourceIndirectBuffer.isNull())
		{
			return false;
		}

		updateTransparentVisibilityPatchArgumentTable(frameIndex,
		                                              sortResources.keyBuffer,
		                                              sortResources.valueBuffer,
		                                              sourceIndirectBuffer,
		                                              targetIndirectBuffer);

		VisibilitySortFeature::TransparentVisibilityFrameResources& frameResources = m_sort.m_transparentVisibilityPatchFrames[frameIndex];
		const uint32_t descriptorSetIndex =
			targetIndirectBuffer == m_streams.getPersistentIndirectStreamBufferRHIHandle(frameIndex) ? 1u : 0u;
		if (frameResources.argumentTables[descriptorSetIndex].isNull()
			|| frameResources.prefixBuffers[0].isNull()
			|| frameResources.prefixBuffers[1].isNull()
			|| frameResources.prefixCapacity < sortResources.paddedElementCount)
		{
			return false;
		}

		const PipelineHandle pipelineHandle = m_sort.m_transparentVisibilityPatchPipelineHandle;
		const rhi::ArgumentTableHandle tableHandle = frameResources.argumentTables[descriptorSetIndex];
		if (pipelineHandle.isNull() || tableHandle.isNull())
		{
			return false;
		}

		const uint32_t elementCount = sortResources.paddedElementCount;
		const uint32_t groupCount = (elementCount + 63u) / 64u;

		shaderio::TransparentVisibilityPatchPushConstants pushConstants{
			.elementCount = sortResources.paddedElementCount,
			.categoryMask = kVisibilitySortCategoryMask,
			.categoryValue = categoryValue,
			.outputOffset = outputOffset,
			.mode = 0u,
			.scanOffset = 0u,
			.scanBufferIndex = 0u,
				.outputCapacity = outputCapacity,
		};

		// Each dispatch records in its own compute-pass scope so the inter-dispatch barriers
		// (which live on the CommandBuffer) can sit between them.
		const auto dispatchPatch = [&](const shaderio::TransparentVisibilityPatchPushConstants& pc)
		{
			rhi::ComputeEncoder* enc = cmdBuffer.beginComputePass();
			enc->setPipeline(pipelineHandle);
			enc->setArgumentTable(0, tableHandle);
			enc->setRootConstants(kPrimaryRootConstantsSlot, std::as_bytes(std::span{&pc, 1}));
			enc->dispatch(rhi::DispatchDesc{.groupCountX = groupCount, .groupCountY = 1u, .groupCountZ = 1u});
			cmdBuffer.endEncoding();
		};

		if (frameResources.prefixReuseBarrierPending)
		{
			recordVisibilityPatchPrefixReuseWriteAfterReadBarrier(cmdBuffer);
			frameResources.prefixReuseBarrierPending = false;
		}

		dispatchPatch(pushConstants);
		recordVisibilityPatchScanReadAfterWriteBarrier(cmdBuffer);

		uint32_t scanBufferIndex = 0u;
		for (uint32_t scanOffset = 1u; scanOffset < elementCount; scanOffset <<= 1u)
		{
			pushConstants.mode = 1u;
			pushConstants.scanOffset = scanOffset;
			pushConstants.scanBufferIndex = scanBufferIndex;
			dispatchPatch(pushConstants);
			recordVisibilityPatchScanReadAfterWriteBarrier(cmdBuffer);
			scanBufferIndex = 1u - scanBufferIndex;
		}

		pushConstants.mode = 2u;
		pushConstants.scanOffset = 0u;
		pushConstants.scanBufferIndex = scanBufferIndex;
		dispatchPatch(pushConstants);
		frameResources.prefixReuseBarrierPending = true;

		// Same-pass/local barrier: final patched indirect args are consumed by
		// drawIndexedIndirect(Count) on the same command stream.
		recordVisibilityPatchIndirectReadBarrier(cmdBuffer);
		return true;
	}

	void VisibilitySetup::prepareVisibilitySortInputs(uint32_t frameIndex)
	{
		uint32_t sceneObjectCount = m_scene.registry.getObjectCount();
		m_sort.prepareVisibilitySortInputs({m_submission, m_deviceState}, frameIndex, sceneObjectCount,
		                                   m_visibilityInputs.gpuCullSceneObjectBuffer);
	}
} // namespace demo
