#include "../frame/FrameOperations.h"
#include "../../core/logger.h"

namespace demo
{
	void PipelineLifecycle::compose(PassExecutor& graph, VisibilityFrameData& visibilityFrame, RenderPath path)
	{
		// Stable borrows into this renderer. Values are republished before each recording.
		m_debugDrawFeature.setDebugSchedule(m_policy.rtSchedule);
        m_radianceCacheFeature.setProbeSchedule(m_policy.rtSchedule, m_policy.introSchedule);
        m_shadowFeature.setShadowInputs(visibilityFrame, m_policy.rtSchedule);
        m_geometryFeature.setVisibilityInputs(visibilityFrame);
        m_surfaceFeature.setVisibilityInputs(visibilityFrame);
        m_postProcessFeature.setCompositeSchedule(m_policy.introSchedule);
        if (path == RenderPath::hybridRT)
		{
			m_reconstructionFeature.setDenoiseSchedule(m_policy.rtSchedule);
			m_rays->passes.rtgiTracePass->setFrameInputs(&m_policy.rtSchedule, &m_policy.introSchedule);
		}
		m_program.compose(graph, path);
	}

	void PipelineLifecycle::compile(PassExecutor& graph)
	{
		graph.compile();
		const auto& screen = m_screenSpaceFeature;
		const auto selected = screen.targets.selected;
		if ((!selected.gtao && (screen.aoPass || !screen.gtaoPipelineHandle.isNull() ||
		        !screen.aoDenoisePipelineHandle.isNull() || !screen.aoArgumentTables.empty() ||
		        !screen.aoDenoiseArgumentTables.empty() || !screen.targets.aoRawImage.isNull() ||
		        !screen.targets.aoDenoisedImage.isNull())) ||
		    (!selected.ssr && (screen.ssrPass || !screen.ssrTracePipelineHandle.isNull() ||
		        !screen.ssrDenoisePipelineHandle.isNull() || !screen.ssrTempArgumentTables.empty() ||
		        !screen.ssrDenoiseArgumentTables.empty() || !screen.ssrLayoutHandle.isNull() ||
		        !screen.targets.ssrRawImage.isNull() || !screen.targets.ssrDenoisedImage.isNull())) ||
		    (!selected.any() && !screen.aoArgumentLayout.isNull()) ||
		    (!selected.bloom && m_postProcessFeature.ownsBloomResources()))
			throw std::logic_error("Excluded screen feature retained resources");
		LOGI("[RenderFeature] generation=%llu compilations=%llu registrations=%llu gtao=%d ssr=%d bloom=%d",
		     static_cast<unsigned long long>(graph.generation()),
		     static_cast<unsigned long long>(graph.compilations()),
		     static_cast<unsigned long long>(graph.registrations()),
		     int(selected.gtao), int(selected.ssr), int(selected.bloom));
		for (uint32_t i = 0; i < graph.getPassCount(); ++i)
			LOGI("[RenderFeature] slot=%u pass=%s", i, graph.getPass(i)->getName());
	}

	void TemporalBindings::syncPostProcessTemporalBindings()
	{
		m_postProcessFeature.bindTemporal({getTAAResolvePipelineHandle(), m_reconstructionFeature.history.frame.metalFxTemporalActive});
	}

	void TemporalBindings::syncPostProcessPassBindings(uint32_t frameIndex)
	{
		m_reconstructionFeature.bindTemporal(m_submission.hasRHIDevice() ? &m_submission.getRHIDevice() : nullptr,
			m_sceneTargets.getSceneDepthImage(), getTAAResolveInputArgumentTable(frameIndex));
		const PostProcessTemporalView temporal{
			.taaResolvePipeline = getTAAResolvePipelineHandle(),
			.metalFxTemporalActive = m_reconstructionFeature.history.frame.metalFxTemporalActive,
		};
		const auto table = [frameIndex](const auto& tables) {
			return frameIndex < tables.size() ? tables[frameIndex] : rhi::ArgumentTableHandle{};
		};
		m_postProcessFeature.bindFrame(m_sceneTargets, frameIndex, temporal,
			table(m_lightingFeature.lightOpaqueInputArgumentTables), table(m_lightingFeature.lightingInputArgumentTables));
	}

	void LightingSetup::syncLightingPassBindings(uint32_t frameIndex)
	{
		rhi::Device* device = m_submission.hasRHIDevice() ? &m_submission.getRHIDevice() : nullptr;
		m_lightingFeature.bindClusters(frameIndex);
		m_temporal.syncPostProcessPassBindings(frameIndex);
		m_lightingFeature.bindShading();
		m_surfaceFeature.bindVelocity(device);
	}

	void IndirectLighting::syncRTGIDenoisePassBindings()
	{
		if (!m_reconstructionFeature.hasDenoiser())
		{
			return;
		}
		m_reconstructionFeature.bindRtgiDenoiseInputs(RTGIDenoiseView{
			.config = &m_radianceCacheFeature.ddgiConfig,
			.renderDevice = &m_submission,
			.traceExtent = m_policy.targets.rtgiTraceExtent,
			.diffuseRawView = m_policy.targets.rtgiDiffuseRawView,
			.diffuseRawImage = m_policy.targets.rtgiDiffuseRaw,
			.reflectionRawView = m_policy.targets.rtReflectionRawView,
			.reflectionRawImage = m_policy.targets.rtReflectionRaw,
			.lightContentKey = m_lightingFeature.lightResources.getLightContentKey(),
		});
	}

	void IndirectLighting::syncRTGITracePassBindings(const RTGITraceInputs& inputs)
	{
		if (!m_rays || !m_rays->passes.rtgiTracePass)
		{
			return;
		}
		m_rays->passes.bindRtgiTracePass(RTGITraceView{
			.asManager = m_rays ? &m_rays->scene.asManager : nullptr,
			.geometryMaterialDB = &m_rays->scene.geometryMaterialDB,
			.config = &m_radianceCacheFeature.ddgiConfig,
			.telemetry = &m_policy.hybridTelemetry,
			.radianceCache = &m_radianceCacheFeature.radianceCache,
			.rayScheduler = &m_policy.rayScheduler,
			.sharcRenderer = &m_radianceCacheFeature.sharcRenderer,
			.renderDevice = &m_submission,
			.traceExtent = m_policy.targets.rtgiTraceExtent,
			.environmentView = m_lightingFeature.iblEnvironmentView,
			.outputView = m_policy.targets.rtgiDiffuseRawView,
			.reflectionRawView = m_policy.targets.rtReflectionRawView,
			.prevDepthView = m_reconstructionFeature.history.surface.getPrevDepthView(),
			.instanceBuffer = inputs.instanceBuffer,
			.geometryVertexArena = inputs.geometryVertexArena,
			.geometryIndexArena = inputs.geometryIndexArena,
			.pointLightBuffer = inputs.pointLightBuffer,
			.spotLightBuffer = inputs.spotLightBuffer,
			.linearRepeatSampler = inputs.linearRepeatSampler,
			.rtgiInstanceCount = m_rays->scene.rtgiInstanceCount,
			.activePointLightCount = inputs.activePointLightCount,
			.activeSpotLightCount = m_lightingFeature.lightResources.getActiveSpotLightCount(),
			.taaHistoryWrittenThisFrame = inputs.taaHistoryWrittenThisFrame,
			.sharcActive = inputs.sharcActive,
			.sharcPairViewRequested = inputs.sharcPairViewRequested,
		});
	}

	void IndirectLighting::syncSHaRCUpdatePassBindings(const SHaRCUpdateInputs& inputs)
	{
		if (!m_radianceCacheFeature.hasCacheUpdate())
		{
			return;
		}
		m_radianceCacheFeature.bindSharcUpdateInputs(SHaRCUpdateView{
			.asManager = m_rays ? &m_rays->scene.asManager : nullptr,
			.geometryMaterialDB = &m_rays->scene.geometryMaterialDB,
			.telemetry = &m_policy.hybridTelemetry,
			.renderDevice = &m_submission,
			.iblEnvironmentView = m_lightingFeature.iblEnvironmentView,
			.linearRepeatSampler = inputs.linearRepeatSampler,
			.pointLightBuffer = inputs.pointLightBuffer,
			.spotLightBuffer = inputs.spotLightBuffer,
			.emissiveLightBuffer = inputs.emissiveLightBuffer,
			.emissiveLightCount = inputs.emissiveLightCount,
			.activePointLightCount = inputs.activePointLightCount,
			.activeSpotLightCount = m_lightingFeature.lightResources.getActiveSpotLightCount(),
			.sharcActive = inputs.sharcActive,
			.furnaceEnabled = inputs.furnaceEnabled,
			.furnaceNormalMode = inputs.furnaceNormalMode,
		});
	}

	void IndirectLighting::syncSHaRCResolvePassBindings(const SHaRCResolveInputs& inputs)
	{
		if (!m_radianceCacheFeature.hasCacheResolve())
		{
			return;
		}
		m_radianceCacheFeature.bindSharcResolveInputs(SHaRCResolvePass::Bindings{
			.renderDevice = &m_submission,
			.active = inputs.active,
			.pairViewRequested = inputs.pairViewRequested,
		});
	}

	void IndirectLighting::syncFlaxDDGIPassBindings(const FlaxDDGIInputs& inputs)
	{
		if (!m_radianceCacheFeature.hasProbes())
		{
			return;
		}
		m_radianceCacheFeature.bindFlaxDDGIInputs(FlaxDDGIView{
			.asManager = m_rays ? &m_rays->scene.asManager : nullptr,
			.geometry = m_rays ? &m_rays->scene.geometryMaterialDB : nullptr,
			.materialSampler = m_data.m_linearRepeatSamplerHandle,
			.iblEnvironmentView = m_lightingFeature.iblEnvironmentView,
			.iblEnvironmentIntensity = inputs.iblEnvironmentIntensity,
			.iblEnvironmentEnabled = inputs.iblEnvironmentEnabled,
		});
	}

	void IndirectLighting::syncGlobalSDFPassBindings(const GlobalSDFInputs& inputs)
	{
		if (!m_radianceCacheFeature.hasGlobalSdf())
		{
			return;
		}
		const DDGIConfig& ddgiConfig = m_radianceCacheFeature.ddgiConfig;
		m_radianceCacheFeature.bindGlobalSDFInputs(GlobalSDFPass::Bindings{
			.ddgiProbeDataPathEnabled = inputs.ddgiProbeDataPathEnabled
				&& !ddgiConfig.usesHardwareProbes(),
			.flaxStyleDDGIRequested = inputs.flaxStyleDDGIRequested,
			.flaxGIFreeze = ddgiConfig.flaxGIFreeze,
			.flaxGISingleStep = ddgiConfig.flaxGISingleStep,
		});
	}

	void IndirectLighting::syncDDGIDebugPassBindings(const DDGIDebugInputs& inputs)
	{
		if (!m_debugDrawFeature.hasProbeDebug())
		{
			return;
		}
		const DDGIConfig& ddgiConfig = m_radianceCacheFeature.ddgiConfig;
		const auto& cascades = m_radianceCacheFeature.flaxDDGICascades;
		m_debugDrawFeature.bindDdgiDebugInputs(DDGIDebugDataView{
			.flaxResources = &m_radianceCacheFeature.flaxDDGIResources,
			.cascades = cascades.empty() ? nullptr : cascades.data(),
			.cascadeCount = static_cast<uint32_t>(cascades.size()),
			.sceneColorHdrFormat = m_sceneTargets.getSceneColorHdrFormat(),
			.sceneDepthFormat = m_sceneTargets.getSceneDepthFormat(),
			.ddgiGamma = ddgiConfig.ddgiGamma,
			.flaxStyleDDGIRequested = inputs.flaxStyleDDGIRequested,
			.ddgiProbeDataPathEnabled = inputs.ddgiProbeDataPathEnabled,
		});
	}

	void PostProcessFeature::bindFrame(SceneTargetAccess& device, uint32_t frameIndex, const PostProcessTemporalView& temporal,
	                                  rhi::ArgumentTableHandle opaque, rhi::ArgumentTableHandle lighting)
	{
		if (bloomPrefilterPass != nullptr)
		{
			bloomPrefilterPass->setBindings(PostProcessPassBindings{
				.target = PostProcessTarget{
					.image = device.getBloomHalfImage(),
					.view = device.getBloomHalfView(),
					.extent = device.getBloomHalfExtent(),
				},
				.pipeline = bloomPrefilterPipeline,
				.inputArgumentTable = frameIndex < bloomPrefilterArgumentTables.size() ? bloomPrefilterArgumentTables[frameIndex] : opaque,
				.temporal = temporal,
			});
		}
		if (bloomDownsamplePass != nullptr)
		{
			BloomDownsamplePassBindings bloomBindings{
				.halfTarget = PostProcessTarget{
					.image = device.getBloomHalfImage(),
					.view = device.getBloomHalfView(),
					.extent = device.getBloomHalfExtent(),
				},
				.quarterTarget = PostProcessTarget{
					.image = device.getBloomQuarterImage(),
					.view = device.getBloomQuarterView(),
					.extent = device.getBloomQuarterExtent(),
				},
				.eighthTarget = PostProcessTarget{
					.image = device.getBloomEighthImage(),
					.view = device.getBloomEighthView(),
					.extent = device.getBloomEighthExtent(),
				},
				.upsampleQuarterTarget = PostProcessTarget{
					.image = device.getBloomUpsampleQuarterImage(),
					.view = device.getBloomUpsampleQuarterView(),
					.extent = device.getBloomUpsampleQuarterExtent(),
				},
				.outputTarget = PostProcessTarget{
					.image = device.getBloomOutputImage(),
					.view = device.getBloomOutputView(),
					.extent = device.getBloomOutputExtent(),
				},
				.downsamplePipeline = bloomDownsamplePipeline,
				.upsamplePipeline = bloomUpsamplePipeline,
				.temporal = temporal,
			};
			for (uint32_t step = 0u; step < kBloomDownsampleStepCount; ++step)
			{
				bloomBindings.stepInputArgumentTables[step] = frameIndex < bloomStepInputArgumentTables.size() && step < bloomStepInputArgumentTables[frameIndex].size()
					? bloomStepInputArgumentTables[frameIndex][step] : rhi::ArgumentTableHandle{};
			}
			bloomDownsamplePass->setBindings(bloomBindings);
		}
		if (finalColorPass != nullptr)
		{
			finalColorPass->setBindings(PostProcessPassBindings{
				.target = PostProcessTarget{
					.image = device.getOutputTextureImage(),
					.view = device.getOutputTextureView(),
					.extent = device.getDisplayExtent(),
				},
				.pipeline = finalColorPipeline,
				.inputArgumentTable = frameIndex < finalColorInputArgumentTables.size() ? finalColorInputArgumentTables[frameIndex] : lighting,
				.temporal = temporal,
			});
		}
	}
}
