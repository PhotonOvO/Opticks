#include "../resources/EnvironmentPath.h"
#include "../frame/FrameTuning.h"
#include "../diagnostics/OwnershipDiagnostics.h"
#include "../renderer/IRenderer.h"
#include "../frame/FrameOperations.h"
#include "RendererPipelines.h"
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
	namespace {
		glm::mat4 resolveSceneLightTransform(const SceneLight& light,
		                                     std::span<const SceneNode> sceneNodes,
		                                     std::span<const GltfNodeData> gltfNodes)
		{
			if (light.nodeIndex >= 0)
			{
				const size_t nodeIndex = static_cast<size_t>(light.nodeIndex);
				if (nodeIndex < sceneNodes.size())
				{
					return sceneNodes[nodeIndex].worldTransform;
				}
				if (nodeIndex < gltfNodes.size())
				{
					return gltfNodes[nodeIndex].worldTransform;
				}
			}
			return glm::mat4(1.0f);
		}

		glm::vec3 sceneLightTravelDirection(const glm::mat4& transform)
		{
			return safeNormalize(glm::vec3(transform * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)),
			                     glm::vec3(-0.45f, -0.8f, -0.25f));
		}

		float sceneLightEffectiveRange(const SceneLight& light, const RenderSceneView& sceneView)
		{
			if (light.range > 0.0f)
			{
				return light.range;
			}
			if (sceneView.sceneBoundsValid)
			{
				return std::max(glm::length(sceneView.sceneBoundsMax - sceneView.sceneBoundsMin) * 1.25f, 4.0f);
			}
			return 32.0f;
		}

	}
	void LightingSetup::updateSceneLights(IndirectLighting& gi, PipelineLifecycle& life, const RenderParams& params, uint32_t frameIndex)
	{
		VKDEMO_CPU_SCOPE("Renderer.UpdateLights");
		// A resolution-scale change rebuilds the RTGI targets (T1.2). Do it before the
		// lighting bindless table is written below so it binds the freshly created views.
		{
			float requestedScale = gi.getDDGIConfig().rtgiResolutionScale;
			if (const char* scaleEnv = std::getenv("MGIP_RTGI_SCALE"))
			{
				requestedScale = std::strtof(scaleEnv, nullptr);
			}
			if (m_policy.targets.rtgiAppliedResolutionScale != std::clamp(requestedScale, 0.5f, 1.0f))
			{
				life.resizeIndirectLightingResources();
			}
		}
		m_lightingFeature.pointLights.clear();
		m_lightingFeature.spotLights.clear();
		if (params.debugOptions.enablePointLights)
		{
			m_lightingFeature.pointLights.reserve(
				std::min<size_t>(params.sceneLights.size(), m_lightingFeature.lightResources.getMaxPointLights()));
			m_lightingFeature.spotLights.reserve(
				std::min<size_t>(params.sceneLights.size(), m_lightingFeature.lightResources.getMaxSpotLights()));
			for (const SceneLight& sceneLight : params.sceneLights)
			{
				if (!sceneLight.enabled)
				{
					continue;
				}
				if (sceneLight.type != SceneLightType::point && sceneLight.type != SceneLightType::spot)
				{
					continue;
				}

				const glm::mat4 worldTransform =
					resolveSceneLightTransform(sceneLight, params.sceneLightSceneNodes, params.sceneLightGltfNodes);
				shaderio::LightData light{};
				light.positionOrDirection = glm::vec3(worldTransform[3]);
				light.intensity = sceneLight.intensity;
				light.color = sceneLight.color;
				light.range = sceneLightEffectiveRange(sceneLight, m_data.m_sceneView);
				light.lightType = sceneLight.type == SceneLightType::spot
					                  ? shaderio::LLightTypeSpot
					                  : shaderio::LLightTypePoint;
				light.spotDirection = sceneLightTravelDirection(worldTransform);
				light.spotInnerAngle = sceneLight.innerConeAngle;
				light.spotOuterAngle = std::max(sceneLight.outerConeAngle, sceneLight.innerConeAngle + 0.001f);

				if (sceneLight.type == SceneLightType::spot)
				{
					if (m_lightingFeature.spotLights.size() < m_lightingFeature.lightResources.getMaxSpotLights())
					{
						m_lightingFeature.spotLights.push_back(light);
					}
				}
				else if (m_lightingFeature.pointLights.size() < m_lightingFeature.lightResources.getMaxPointLights())
				{
					m_lightingFeature.pointLights.push_back(light);
				}
			}
			if (params.debugOptions.enableTestPointLights)
			{
				// Synthetic 128 point lights for clustered-culling / multi-light stress tests
				// (opt-in via `--with-test-lights` or the UI checkbox).
				for (const shaderio::LightData& light : m_uniforms.getTestPointLights())
				{
					if (m_lightingFeature.pointLights.size() >= m_lightingFeature.lightResources.getMaxPointLights())
					{
						break;
					}
					m_lightingFeature.pointLights.push_back(light);
				}
			}
		}
		gi.rebuildFlaxRadianceSources();

		const shaderio::CameraUniforms* camera = params.cameraUniforms;
		const rhi::Extent2D extent = m_sceneTargets.getSceneExtent();
		const glm::mat4 view = camera != nullptr ? camera->view : glm::mat4(1.0f);
		const glm::mat4 projection = camera != nullptr ? camera->projection : glm::mat4(1.0f);
		const glm::mat4 inverseView = glm::inverse(view);
		const uint32_t tileCountX = (extent.width + shaderio::LTileSizeX - 1u) / shaderio::LTileSizeX;
		const uint32_t tileCountY = (extent.height + shaderio::LTileSizeY - 1u) / shaderio::LTileSizeY;
		shaderio::LightingUniforms lightingUniforms{};
		const shaderio::ShadowUniforms* shadowData = getCSMShadowResources().getShadowUniformsData();
		if (shadowData != nullptr)
		{
			for (int i = 0; i < shaderio::LCascadeCount; ++i)
			{
				lightingUniforms.light.worldToShadow[i] = shadowData->cascadeViewProjection[i];
			}
			const shaderio::CascadeShadowParams& sourceCascadeParams = shadowData->cascadeSplitDistances;
			shaderio::CascadeShadowParams& lightingCascadeParams =
				lightingUniforms.light.cascadeSplitDistances;
			lightingCascadeParams.x = sourceCascadeParams.x;
			lightingCascadeParams.y = sourceCascadeParams.y;
			lightingCascadeParams.z = sourceCascadeParams.z;
			lightingCascadeParams.w = sourceCascadeParams.w;
			lightingCascadeParams.invDepthRange = sourceCascadeParams.invDepthRange;
			lightingCascadeParams.worldTexelSize = sourceCascadeParams.worldTexelSize;
		}
	lightingUniforms.light.lightDirectionAndShadowStrength =
		glm::vec4(glm::normalize(-params.lightSettings.direction), params.lightSettings.shadowStrength);
	lightingUniforms.light.lightColorAndNormalBias =
		glm::vec4(params.lightSettings.color, params.lightSettings.normalBias);
	const glm::vec3 effectiveLightDirection = glm::normalize(-params.lightSettings.direction);
	const glm::vec3 effectiveLightColor = params.lightSettings.color;
	const glm::vec3 lightDirectionDelta = effectiveLightDirection - m_radianceCacheFeature.cachedLightDirection;
	const glm::vec3 lightColorDelta = effectiveLightColor - m_radianceCacheFeature.cachedLightColor;
	const bool flaxLightChanged = m_radianceCacheFeature.cachedFlaxLightValid
		&& (glm::dot(lightDirectionDelta, lightDirectionDelta) > 1.0e-8f
			|| glm::dot(lightColorDelta, lightColorDelta) > 1.0e-8f);
	// Cache for FlaxDDGI trace shader (R5: use real scene light, not hardcoded).
	m_radianceCacheFeature.cachedLightDirection = effectiveLightDirection;
	m_radianceCacheFeature.cachedLightColor = effectiveLightColor;
	m_radianceCacheFeature.cachedFlaxLightValid = true;
	if (flaxLightChanged && m_radianceCacheFeature.hasProbes())
	{
		// Probe history stores direct-sun injection and must not survive a light edit.
		m_radianceCacheFeature.resetProbes();
	}
		lightingUniforms.light.ambientColorAndTexelSize =
			glm::vec4(params.lightSettings.ambient,
			          1.0f / static_cast<float>(std::max(1u, getCSMShadowResources().getCascadeResolution())));
		lightingUniforms.light.shadowMetrics =
			glm::vec4(1.0f / static_cast<float>(std::max(1u, getCSMShadowResources().getCascadeResolution())),
			          params.lightSettings.depthBias,
			          params.lightSettings.normalBias,
			          static_cast<float>(getCSMShadowResources().getCascadeCount()));
		const bool disableIBLForFlax = gi.isFlaxStyleDDGIRequested()
			&& (gi.getDDGIConfig().flaxGIDisableIBL || params.debugOptions.flaxGIDisableIBL);
		const bool flaxIBLEnvironmentEnabled =
			params.debugOptions.enableIBL && !disableIBLForFlax && getIBLEnvironmentLoaded();
		const float requestedIBLEnvironmentIntensity =
			std::max(params.debugOptions.iblIntensity, 0.0f);
		const bool flaxIBLEnvironmentChanged =
			flaxIBLEnvironmentEnabled != m_lightingFeature.cachedIBLEnvironmentEnabled
			|| (flaxIBLEnvironmentEnabled
				&& std::abs(requestedIBLEnvironmentIntensity - m_cachedIBLEnvironmentIntensity) > 1.0e-4f);
		m_lightingFeature.cachedIBLEnvironmentEnabled = flaxIBLEnvironmentEnabled;
		m_cachedIBLEnvironmentIntensity =
			flaxIBLEnvironmentEnabled ? requestedIBLEnvironmentIntensity : 0.0f;
		if (flaxIBLEnvironmentChanged && m_radianceCacheFeature.hasProbes())
		{
			// Environment miss radiance is accumulated into probe history. Any
			// effective IBL state/intensity change must discard the old field.
			m_radianceCacheFeature.resetProbes();
		}
		lightingUniforms.light.iblParams =
			glm::vec4(params.debugOptions.enableIBL && !disableIBLForFlax ? 1.0f : 0.0f,
			          params.debugOptions.iblIntensity,
			          static_cast<float>(m_lightingFeature.iblResources.isSplitSumReady()
				                             ? m_lightingFeature.iblResources.getMaxMipLevel()
				                             : (getIBLEnvironmentMipCount() > 0
					                                ? getIBLEnvironmentMipCount() - 1u
					                                : 0u)),
			          getIBLEnvironmentLoaded() ? 1.0f : 0.0f);
		lightingUniforms.light.reflectionProbeCenter = glm::vec4(params.debugOptions.reflectionProbeCenter,
            float(std::max(1u,m_lightingFeature.localProbeMips)-1u));
        lightingUniforms.light.reflectionProbeExtent = glm::vec4(params.debugOptions.reflectionProbeExtent,
            !m_lightingFeature.localProbeView.isNull() && glm::all(glm::greaterThan(params.debugOptions.reflectionProbeExtent,glm::vec3(0))) ? 1.f : 0.f);
        lightingUniforms.light.iblDebugInfo =
			glm::vec4(static_cast<float>(params.debugOptions.iblDebugMode),
			          m_lightingFeature.iblResources.isSplitSumReady() ? 1.0f : 0.0f,
                      params.debugOptions.referenceSkyYaw, float(params.debugOptions.frontierAov));
		// indirectLightingLifecycleInfo.x: AO active (RTAO if active, else GTAO if RTGI is off & pipelines ready).
		// indirectLightingLifecycleInfo.y: SSR active (suppressed when RTGI reflections replace SSR).
		// indirectLightingLifecycleInfo.z: RTGI debug view selector.
		// indirectLightingLifecycleInfo.w: 2.B Stochastic RT Direct Lighting active (bypasses CSM + point-light loop).
		const bool gtaoActive = !gi.isRTGIEnabled() && !gi.isRTAOActive()
			&& params.debugOptions.enableAO && m_screenSpaceFeature.gtaoReady();
		const bool aoActive = gi.isRTAOActive() || gtaoActive;
		const bool ssrActive = !gi.isRTGIEnabled()
			&& params.debugOptions.enableSSR && m_screenSpaceFeature.ssrReady();
		lightingUniforms.light.indirectLightingLifecycleInfo =
			glm::vec4(aoActive ? 1.0f : 0.0f,
			          ssrActive ? 1.0f : 0.0f,
			          gi.isRTGIEnabled() ? static_cast<float>(gi.getDDGIConfig().rtgiDebugView) : 0.0f,
			          gi.isHybridRTDirectLightingActive() ? 1.0f : 0.0f);
		// DDGI sampling (Wave D3-1): only flag the path on when every GPU-side
		// dependency exists (volume, position BDA, lighting atlas views). The
		// zero-initialized fields otherwise keep the shader on the original
		// ambient/IBL path (ddgiGridDimsAndEnabled.w == 0). FlaxGI currently
		// bridges through the same probe atlases, so this uses the shared probe
		// data gate rather than the Current-DDGI-only mode gate.
		const DDGIConfig& ddgiConfig = gi.getDDGIConfig();
        lightingUniforms.light.hasSurfaceAux = m_sceneTargets.m_requireMaterialAlpha ? 1u : 0u;
        lightingUniforms.light.sunTanAngularRadius = params.debugOptions.frontierSoftSun
            ? std::tan(std::max(0.f, ddgiConfig.rtSunAngularRadius)) : 0.f;
		if (gi.isFlaxStyleDDGIRequested())
		{
			const uint32_t sourceCount = static_cast<uint32_t>(std::min<size_t>(
				m_radianceCacheFeature.flaxRadianceSources.size(), static_cast<size_t>(shaderio::LFlaxDDGIMaxRadianceSources)));
			lightingUniforms.light.ddgiFlaxRadianceSourceParams =
				glm::uvec4(sourceCount, ddgiConfig.usesHardwareProbes() ? 1u : 0u, 0u, 0u);
			for (uint32_t sourceIndex = 0; sourceIndex < sourceCount; ++sourceIndex)
			{
				lightingUniforms.light.ddgiFlaxRadianceSources[sourceIndex] =
					m_radianceCacheFeature.flaxRadianceSources[sourceIndex];
			}
		}
		const float flaxGIDebugMode = static_cast<float>(std::max(params.debugOptions.flaxGIDebugMode, 0));
		const float flaxGIDebugScale = std::max(params.debugOptions.flaxGIDebugScale, 0.0f);
		const float rtgiFlag = gi.isRTGIEnabled() ? 1.0f : 0.0f;
		lightingUniforms.light.ddgiParams2 = glm::vec4(0.0f, flaxGIDebugMode, flaxGIDebugScale, rtgiFlag);
		const FlaxGIOutputSnapshot flaxOutput = m_radianceCacheFeature.hasProbes()
			? m_radianceCacheFeature.lightingSnapshot(params.debugOptions, m_reconstructionFeature.history.frame.temporalFrameCounter)
			: FlaxGIOutputSnapshot{};
		const bool flaxTexturesReady = gi.isDDGIProbeDataPathEnabled() && m_radianceCacheFeature.hasProbes()
			&& m_radianceCacheFeature.probesReady() && flaxOutput.isValid()
			&& !m_radianceCacheFeature.probeData().isNull()
			&& !m_radianceCacheFeature.probeDistance(flaxOutput.atlas.parity).isNull()
			&& !m_radianceCacheFeature.probeIrradiance(flaxOutput.atlas.parity).isNull();
		if (flaxTexturesReady)
		{
			lightingUniforms.light.ddgiGridDimsAndEnabled = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			lightingUniforms.light.ddgiParams0 =
				glm::vec4(ddgiConfig.ddgiWeight, ddgiConfig.ddgiGamma, ddgiConfig.normalBias, 0.0f);
			const uint32_t cascadeCount =
				std::min(flaxOutput.spatial.cascadeCount, kFlaxGIMaxPublishedCascades);
			lightingUniforms.light.ddgiFlaxEnabledAndCascades =
				glm::vec4(1.0f,
				          static_cast<float>(cascadeCount),
				          1.0f,
				          ddgiConfig.viewBias);
			for (uint32_t c = 0; c < cascadeCount; ++c)
			{
				const FlaxGICascadeSpatialSnapshot& cascade = flaxOutput.spatial.cascades[c];
				lightingUniforms.light.ddgiFlaxOriginAndSpacing[c] =
					glm::vec4(cascade.origin[0], cascade.origin[1], cascade.origin[2], cascade.spacing);
				lightingUniforms.light.ddgiFlaxBlendOrigin[c] =
					glm::vec4(cascade.blendOrigin[0], cascade.blendOrigin[1], cascade.blendOrigin[2], 0.0f);
				lightingUniforms.light.ddgiFlaxScrollOffsets[c] =
					glm::ivec4(cascade.scrollOffset[0], cascade.scrollOffset[1], cascade.scrollOffset[2], 0);
			}
			lightingUniforms.light.ddgiFlaxCountsAndRays =
				glm::uvec4(flaxOutput.spatial.probeCounts[0],
				           flaxOutput.spatial.probeCounts[1],
				           flaxOutput.spatial.probeCounts[2],
				           ddgiConfig.raysPerProbe);
			lightingUniforms.light.ddgiFlaxGammaWeightMaxDist =
				glm::vec4(ddgiConfig.ddgiGamma,
				          ddgiConfig.probeHistoryWeight,
				          ddgiConfig.maxDistance,
				          ddgiConfig.indirectLightingIntensity);
			lightingUniforms.light.ddgiFlaxFallbackIrradiance =
				glm::vec4(ddgiConfig.fallbackIrradiance.x,
				          ddgiConfig.fallbackIrradiance.y,
				          ddgiConfig.fallbackIrradiance.z,
				          ddgiConfig.normalBias);
		}

const shaderio::LightCoarseCullingUniforms coarseUniforms{
			.viewProjection = camera != nullptr ? camera->viewProjection : glm::mat4(1.0f),
			.cameraRight = glm::vec4(glm::normalize(glm::vec3(inverseView[0])), 0.0f),
			.cameraUp = glm::vec4(glm::normalize(glm::vec3(inverseView[1])), 0.0f),
			.screenTileInfo = glm::vec4(extent.width, extent.height, tileCountX, tileCountY),
			.lightCountInfo = glm::vec4(static_cast<float>(m_lightingFeature.pointLights.size()),
			                            static_cast<float>(m_lightingFeature.spotLights.size()),
                                        static_cast<float>(m_lightingFeature.localShadowTileSize),
                                        m_lightingFeature.staticIrradianceView.isNull() ? 0.f :
                                            (m_lightingFeature.hasLocalCaptures ? 2.f : 1.f)),
			.debugInfo = glm::vec4(params.debugOptions.showLightCoarseCullingHeatmap ? 1.0f : 0.0f,
			                       params.debugOptions.showClusteredLightingHeatmap ? 1.0f : 0.0f,
			                       params.debugOptions.showClusteredLightingOverflow ? 1.0f : 0.0f,
			                       params.debugOptions.enableClusteredLighting ? 1.0f : 0.0f),
		};
		const shaderio::ClusteredLightUniforms clusteredUniforms{
			.screenSizeAndClusterInfo = glm::vec4(extent.width, extent.height, shaderio::LClusterGridSizeX,
			                                      shaderio::LClusterGridSizeY),
			.clusterZAndLightInfo = glm::vec4(shaderio::LClusterGridSizeZ, shaderio::LMaxLightsPerCluster,
			                                  static_cast<float>(m_lightingFeature.pointLights.size()),
			                                  static_cast<float>(m_lightingFeature.spotLights.size())),
			.clipInfo = glm::vec4(0.01f, 1000.0f, 1.0f, 0.0f),
			.debugInfo = glm::vec4(params.debugOptions.enableClusteredLighting ? 1.0f : 0.0f,
			                       params.debugOptions.showClusteredLightingHeatmap ? 1.0f : 0.0f,
			                       params.debugOptions.showClusteredLightingOverflow ? 1.0f : 0.0f,
			                       (m_reconstructionFeature.history.frame.temporalFrameCounter % shaderio::LClusterStatsPeriod) == 0u
			                         ? 1.0f : 0.0f),
			.viewMatrix = view,
			.projectionMatrix = projection,
			.invProjectionMatrix = glm::inverse(projection),
			.invViewMatrix = inverseView,
		};
		m_lightingFeature.lightResources.updateLights(frameIndex, m_lightingFeature.pointLights, m_lightingFeature.spotLights);
		m_lightingFeature.lightResources.updateUniforms(frameIndex, lightingUniforms, coarseUniforms, clusteredUniforms);
		updateLightingArgumentTable(gi, frameIndex, flaxOutput);
	}

}
