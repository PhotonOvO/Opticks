#include "../frame/FrameOperations.h"
#include "../../core/ProfilerMarkers.h"
#include "../view/ClipSpaceConvention.h"
#include "../resources/UploadUtils.h"
#include "../resources/ArgumentTables.h"
#include "../gpu_scene/SceneUploadPlan.h"
#include "../../loader/GltfLoader.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <utility>

namespace demo
{
	void IndirectLighting::updateRTSchedule()
	{
		if (!m_data.m_useHybridGraph) { m_policy.rtSchedule = {}; return; }
		const DDGIConfig& config = getDDGIConfig();

		HybridRTSettings settings{};
		settings.mode = (config.rtgiEnabled || config.hybridRTDirectLightingEnabled)
			? RTMode::HybridRT
			: RTMode::Off;
		settings.bounceCount = config.rtgiBounceCount;
		settings.indirectStrength = config.rtgiIntensity;
		settings.propagationCellSize = config.radianceCacheEnabled ? config.radianceCacheCellSize : 0.0f;
		settings.resolutionScale = config.rtgiResolutionScale;
		settings.reflectionRoughnessCutoff = config.rtgiReflectionRoughnessCutoff;
		settings.diagnostics = true;

		RTFurnaceMode furnace = RTFurnaceMode::Off;
		if (isRTGIFurnaceEnabled())
		{
			furnace = isRTGIFurnaceNormalMode() ? RTFurnaceMode::Normal
				: (getRTGIFurnaceAlbedoOverride() >= 2u ? RTFurnaceMode::HitTinted
					: (isRTGIFurnaceHitMode() ? (isRTGIFurnaceGrayAlbedo() ? RTFurnaceMode::HitAlbedo
						: RTFurnaceMode::HitWhite)
						: RTFurnaceMode::Miss));
		}

		m_policy.rtSchedule = rtBuildSchedule(settings, furnace, m_rays->scene.asManager.isValid());

		// Feature 002: the IntroSample schedule is the authority for which substitutes a step
		// replaces, but the passes consult this feature-001 schedule. Fold the intro suppression in
		// here instead of teaching every pass a second schedule (Reference mode is the case that
		// mattered: it replaces shadows but never builds a HybridRT feature schedule).
		{
			const uint32_t intro = m_policy.introSchedule.suppressedSubstitutes;
			uint32_t suppressed = m_policy.rtSchedule.suppressedSubstitutes;
			if ((intro & static_cast<uint32_t>(IntroSubstitute::CSMShadow)) != 0u
			    || (intro & static_cast<uint32_t>(IntroSubstitute::ShadowAtlas)) != 0u)
			{
				suppressed |= static_cast<uint32_t>(RTSubstitute::ShadowMap);
			}
			if ((intro & static_cast<uint32_t>(IntroSubstitute::SSR)) != 0u)
			{
				suppressed |= static_cast<uint32_t>(RTSubstitute::ScreenSpaceReflection);
			}
			if ((intro & static_cast<uint32_t>(IntroSubstitute::GTAO)) != 0u)
			{
				suppressed |= static_cast<uint32_t>(RTSubstitute::GroundTruthAO);
			}
			// Shadow maps are only replaced when RT Direct or Reference PT owns direct lighting.
			// feature-001's rtBuildSchedule suppresses ShadowMap for any HybridRT mode, which
			// otherwise leaves Steps 2-3 (RTGI on, RT Direct off) sampling an unrendered CSM.
			if (!isHybridRTDirectLightingActive() && m_policy.introSchedule.mode != IntroMode::Reference)
			{
				suppressed &= ~static_cast<uint32_t>(RTSubstitute::ShadowMap);
			}
			m_policy.rtSchedule.suppressedSubstitutes = suppressed;
		}

		// Log once per shape change so a capture states which features were scheduled.
		const bool hardwareProbes = config.enabled && config.usesHardwareProbes() && !m_policy.rtSchedule.entryCount;
		const uint32_t state = (static_cast<uint32_t>(hardwareProbes) << 24)
			| (static_cast<uint32_t>(m_policy.rtSchedule.entryCount) << 8)
			| (m_policy.rtSchedule.suppressedSubstitutes & 0xFFu)
			| (static_cast<uint32_t>(m_policy.rtSchedule.furnaceMode) << 16);
		if (state != m_policy.rtScheduleLoggedState)
		{
			m_policy.rtScheduleLoggedState = state;
			std::fprintf(stderr,
				"[RTSchedule] mode=%s furnace=%s features=%u suppressed=0x%02X\n",
				hardwareProbes ? "rt-ddgi" : rtModeName(settings.mode), rtFurnaceModeName(m_policy.rtSchedule.furnaceMode),
				m_policy.rtSchedule.entryCount, m_policy.rtSchedule.suppressedSubstitutes);
		}
	}

	bool IndirectLighting::isIntroReferenceAvailable() const
	{
#if DEMO_FRONTIER_DXIL_PT || DEMO_HAS_INTRO_REFERENCE_KERNEL
		return supportsPath(m_product, RenderPath::pathTracing) && m_data.m_useHybridGraph && m_submission.hasRHIDevice() && m_submission.getRHIDevice().queryCapabilities().rayQueryInCompute;
#else
		return false;
#endif
	}

	void IndirectLighting::setIntroSchedule(const IntroFrameSchedule& requested)
	{
		auto schedule = requested;
		{
			if (const char* reason = unsupportedIntroPass(schedule, rendererSupport()))
			{
				if (schedule.mode == IntroMode::Reference) throw std::runtime_error(reason);
				LOGW("[Renderer] %s, keeping raster substitutes", reason);
				schedule = introBuildSchedule({.step = kIntroFallbackStep, .rayTracingAvailable = false});
				schedule.clampedToFallback = true;
			}
		}
		const bool modeChanged = m_policy.introSchedule.mode != schedule.mode;
		m_policy.introSchedule = schedule;
		if (modeChanged)
		{
			m_reconstructionFeature.history.frame.reference.restartedThisFrame = true;
		}
		// Turning Reference PT on in a live DDGI session needs the scene acceleration structure
		// just like enabling RTGI does in setDDGIConfig().
		if (schedule.mode == IntroMode::Reference && m_submission.hasRHIDevice()
		    && isIntroReferenceAvailable()
		    && (!m_rays || !m_rays->scene.asManager.isValid()))
		{
			if (!m_scene.sceneDrawRecords.empty())
			{
				rebuildRayTracingScene(
					m_scene.upload.active != nullptr ? *m_scene.upload.active : m_scene.upload.storage,
					"acceleration structure");
			}
		}
		(void)ensureSHaRCResources();
	}

	bool IndirectLighting::ensureSHaRCResources()
	{
		if (!m_data.m_useHybridGraph || !m_submission.hasRHIDevice())
		{
			return false;
		}
		// The telemetry block exists even when the cache is off: the diffuse/specular trace
		// counters are useful for every step, not only Step 5+.
		if (!m_policy.hybridTelemetry.isReady())
		{
			(void)m_policy.hybridTelemetry.init(m_submission);
		}
		if (!isSHaRCActive())
		{
			return false;
		}
		if (m_radianceCacheFeature.sharcRenderer.isReady())
		{
			return true;
		}
		// Creating GPU objects while a command buffer is recording is a lifecycle violation, so the
		// cache is created here (settings changes / frame start) and only awaited inside the pass.
		return m_radianceCacheFeature.sharcRenderer.init(m_submission, m_policy.hybridTelemetry.getCounterBuffer());
	}

	void IndirectLighting::setIntroReferenceTargetSamples(uint32_t samples)
	{
		m_reconstructionFeature.history.frame.reference.targetSamples = samples;
	}

	void IndirectLighting::setReferenceSampling(uint32_t seed, uint32_t blockSize, uint32_t output, bool restart)
	{
		if (output > 15u || seed > 0xffffffu || !blockSize || blockSize > kReferenceSamplesPerDispatch)
			throw std::invalid_argument("Reference seed or dispatch size out of range");
		auto& reference = m_reconstructionFeature.history.frame.reference;
		if (restart || reference.seed != seed) reference.restartedThisFrame = true;
		reference.output = output;
		reference.seed = seed;
		reference.blockSize = blockSize;
	}

	void IndirectLighting::setIntroReferenceMaxBounces(uint32_t bounces)
	{
		const uint32_t clamped = std::clamp(bounces, 1u, 16u);
		if (m_reconstructionFeature.history.frame.reference.maxBounces != clamped || m_reconstructionFeature.history.frame.reference.maxDiffuseBounces != clamped)
		{
			m_reconstructionFeature.history.frame.reference.maxBounces = clamped;
			m_reconstructionFeature.history.frame.reference.maxDiffuseBounces = clamped;
			m_reconstructionFeature.history.frame.reference.restartedThisFrame = true;
		}
	}

	bool IndirectLighting::recordIntroReference(const PassContext& context)
	{
		if (context.commandBuffer == nullptr || context.params == nullptr
		    || context.params->cameraUniforms == nullptr)
		{
			return false;
		}
		// Reference mode bypasses the step table entirely; a realtime step never runs this pass.
		if (m_policy.introSchedule.mode != IntroMode::Reference)
		{
			return false;
		}
		if ((!m_rays || !m_rays->scene.asManager.isValid()))
		{
			return false;
		}
		if (!m_rtReference)
			m_rtReference = std::make_unique<ReferenceResources>(m_submission, m_reconstructionFeature, m_peerUi.m_imguiHost);
		if (!m_rtReference->m_introReferenceReady)
		{
			if (!m_rtReference->initIntroReferenceResources())
			{
				m_rtReference->shutdownIntroReferenceResources();
				return false;
			}
			m_rtReference->m_introReferenceReady = true;
		}

		rhi::Device& device = m_submission.getRHIDevice();
		const rhi::Extent2D extent = m_sceneTargets.getSceneExtent();
		static bool loggedGuard = false;
		const auto output = m_reconstructionFeature.history.frame.reference.output;
        auto& target = output ? m_rtReference->m_primaryHitTarget : m_rtReference->m_introReferenceTarget;
        auto& initialized = output ? m_reconstructionFeature.history.frame.initializedPrimaryHitImage
                                   : m_reconstructionFeature.history.frame.initializedReferenceImage;
        if (!target.ensure(device, extent))
		{
			if (!loggedGuard) { loggedGuard = true; LOGI("[IntroRef] guard: target ensure failed (%ux%u)", extent.width, extent.height); }
			return false;
		}

		const shaderio::CameraUniforms& camera = *context.params->cameraUniforms;
		const DirectionalLightSettings& sun = context.params->lightSettings;
		const glm::vec3 forward{-camera.view[0][2], -camera.view[1][2], -camera.view[2][2]};
		const glm::vec3 right{camera.view[0][0], camera.view[1][0], camera.view[2][0]};

		// A reference render must restart whenever anything that changes converged radiance changes.
		// Hashing it here keeps the accumulator honest without threading a revision through the camera.
		uint64_t revision = 1469598103934665603ull;
		const auto mix = [&revision](float v)
		{
			revision = (revision ^ static_cast<uint64_t>(std::bit_cast<uint32_t>(v))) * 1099511628211ull;
		};
		mix(camera.cameraPosition.x);
		mix(camera.cameraPosition.y);
		mix(camera.cameraPosition.z);
		mix(forward.x); mix(forward.y); mix(forward.z);
		mix(right.x); mix(right.y); mix(right.z);
		mix(static_cast<float>(extent.width));
		mix(static_cast<float>(extent.height));
		mix(sun.direction.x); mix(sun.direction.y); mix(sun.direction.z);
		const float sunRadius = context.params->debugOptions.sunRadius(getDDGIConfig().rtSunAngularRadius);
        mix(sunRadius);
        mix(sun.color.r); mix(sun.color.g); mix(sun.color.b);
		mix(static_cast<float>(m_policy.introSchedule.activeStep));
		// Local analytic lights change converged radiance, so a light being added, moved, retinted or
		// dimmed must restart the accumulator. Without this the reference blended samples from two
		// different lighting states (feature 002 review, "PT reset condition" gap).
		mix(static_cast<float>(m_peerLighting.getActivePointLightCount()));
		mix(static_cast<float>(m_lightingFeature.lightResources.getActiveSpotLightCount()));
		// Counts and source SceneLight fields miss same-count movement of scripted lights and
		// transformed world-space light nodes. Key the actual uploaded light contents as well.
		revision = (revision ^ m_peerLighting.getLightContentKey()) * 1099511628211ull;
		for (const SceneLight& light : context.params->sceneLights)
		{
			if (!light.enabled)
			{
				continue;
			}
			mix(static_cast<float>(light.type));
			mix(light.color.r); mix(light.color.g); mix(light.color.b);
			mix(light.intensity);
			mix(light.range);
			mix(light.innerConeAngle);
			mix(light.outerConeAngle);
			mix(static_cast<float>(light.nodeIndex));
		}
		// Geometry / material publication generation: a re-published scene invalidates every sample.
		const uint64_t publicationGeneration = m_rays->scene.lastUpdate.revision;
		revision = (revision ^ publicationGeneration) * 1099511628211ull;
		revision = (revision ^ m_rays->scene.topology) * 1099511628211ull;
		mix(camera.projection[0][0]);
		mix(camera.projection[1][1]);
		mix(context.params->debugOptions.enableIBL ? 1.0f : 0.0f);
        if (context.params->debugOptions.enableIBL)
        {
            mix(context.params->debugOptions.iblIntensity);
            mix(context.params->debugOptions.referenceSkyYaw);
        }
		mix(static_cast<float>(m_reconstructionFeature.history.frame.reference.maxBounces));
		if (std::getenv("MGIP_REF_REVISION_TRACE") != nullptr)
		{
			static uint64_t logged = 0;
			if (logged != revision)
			{
				logged = revision;
				LOGI("[RefRevision] hash=%llu lights=%zu point=%u spot=%u generation=%llu",
				     static_cast<unsigned long long>(revision), context.params->sceneLights.size(),
				     m_peerLighting.getActivePointLightCount(), m_lightingFeature.lightResources.getActiveSpotLightCount(),
				     static_cast<unsigned long long>(publicationGeneration));
			}
		}

		const rhi::TextureSubresourceRange colorRange{
			.aspect = rhi::TextureAspect::color,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1,
		};
		if (initialized != target.image())
		{
			const rhi::TextureBarrier initAccum{
				.texture = target.image(),
				.before = rhi::ResourceState::Undefined,
				.after = rhi::ResourceState::ShaderWrite,
				.range = colorRange,
			};
			context.commandBuffer->resourceBarrier(std::span{&initAccum, 1}, {});
			initialized = target.image();
			if (!output) m_reconstructionFeature.history.frame.reference.restartedThisFrame = true;
		}

		const bool furnaceActive = isRTGIFurnaceEnabled() && !isRTGIFurnaceNormalMode();
		// Block size for this dispatch: the furnace identity is per sample (E == PI exactly), so it must
		// not be averaged over a block of noisy samples. Set on the master state so the sample counter and
		// the kernel agree on how much was dispatched.
		m_reconstructionFeature.history.frame.reference.samplesPerDispatch =
			furnaceActive ? 1u : m_reconstructionFeature.history.frame.reference.blockSize;
		const uint32_t samplesBefore = m_reconstructionFeature.history.frame.reference.accumulatedSamples;
		const bool restartRequested = m_reconstructionFeature.history.frame.reference.restartedThisFrame ||
		                              m_reconstructionFeature.history.frame.reference.lastRevisionHash != revision;
		const bool shouldTrace = output || introAdvanceReference(m_reconstructionFeature.history.frame.reference, revision, furnaceActive);
		m_reconstructionFeature.history.frame.reference.tracedThisFrame = shouldTrace;
		if (shouldTrace)
		{
			IntroReferenceInputs in{};
			in.cameraPosition[0] = camera.cameraPosition.x;
			in.cameraPosition[1] = camera.cameraPosition.y;
			in.cameraPosition[2] = camera.cameraPosition.z;
			in.cameraForward[0] = forward.x;
			in.cameraForward[1] = forward.y;
			in.cameraForward[2] = forward.z;
			in.cameraRight[0] = right.x;
			in.cameraRight[1] = right.y;
			in.cameraRight[2] = right.z;
			// Vertical fov is recovered from the projection matrix rather than plumbed separately.
			in.verticalFovRadians = 2.0f * std::atan(1.0f / std::max(1e-6f, std::abs(camera.projection[1][1])));
			in.aspect = extent.height != 0u
				? static_cast<float>(extent.width) / static_cast<float>(extent.height) : 1.0f;
			const glm::vec3 toLight = glm::normalize(-sun.direction);
			in.sunToLight[0] = toLight.x;
			in.sunToLight[1] = toLight.y;
			in.sunToLight[2] = toLight.z;
			in.sunIntensity = furnaceActive ? 0.0f : 1.0f;
			in.sunColor[0] = sun.color.r;
			in.sunColor[1] = sun.color.g;
			in.sunColor[2] = sun.color.b;
			// The reference tracer must honour the SAME environment gate as the real-time path
			// (`params.debugOptions.enableIBL`), otherwise the reference contains a sky term the
			// real-time renderer never had and the comparison is not like-for-like. That mismatch was
			// measured as -27% on a view that looks out of the building (verification.md, 2026-12-08).
			// Furnace keeps 1.0: its "miss" identity is defined against the environment being visible.
			in.environmentIntensity = furnaceActive ? 1.0f : 0.0f;
            if (!furnaceActive && context.params->debugOptions.enableIBL)
            {
                if (!m_peerLighting.getIBLEnvironmentLoaded())
                    throw std::runtime_error("Reference HDR environment unavailable");
                in.environmentIntensity = std::max(0.0f,context.params->debugOptions.iblIntensity);
                in.environmentYaw = context.params->debugOptions.referenceSkyYaw;
            }
			in.pointLightCount = furnaceActive ? 0u : m_peerLighting.getActivePointLightCount();
			in.spotLightCount = furnaceActive ? 0u : m_lightingFeature.lightResources.getActiveSpotLightCount();
			in.width = extent.width;
			in.height = extent.height;
			in.forceDiffuseOnly = getenv("MGIP_REF_FORCE_DIFFUSE") != nullptr ? 1u : 0u;
			// Same sun disc the real-time direct path uses, so the two cannot disagree on penumbra
			// width or on the specular sun response.
			in.sunAngularRadius = sunRadius;
			in.emissiveLightCount = m_rays->scene.geometryMaterialDB.getEmissiveLightCount();
			if (const char* termEnv = std::getenv("MGIP_REF_TERMS"); termEnv != nullptr)
			{
				in.disableTerms = static_cast<uint32_t>(std::max(0, std::atoi(termEnv)));
				// bit3 (8) = local-light NEE at the primary vertex only; splits the reference into the
				// same primary/secondary lanes the real-time pipeline can be ablated into.
				in.localNeePrimaryOnly = (in.disableTerms & 8u) != 0u ? 1u : 0u;
			}

			// introAdvanceReference has already incremented accumulatedSamples for this dispatch.
			// The shader expects the count of samples *already* in the accumulator (0 on the first
			// sample after a restart so introAccumulateSample overwrites with weight 1.0).
			ReferenceAccumulatorState dispatchState = m_reconstructionFeature.history.frame.reference;
			const uint32_t dispatchedBlock = m_reconstructionFeature.history.frame.reference.samplesPerDispatch != 0u
				? m_reconstructionFeature.history.frame.reference.samplesPerDispatch : 1u;
			dispatchState.accumulatedSamples =
				m_reconstructionFeature.history.frame.reference.accumulatedSamples > dispatchedBlock
					? (m_reconstructionFeature.history.frame.reference.accumulatedSamples - dispatchedBlock)
					: 0u;
			dispatchState.restartedThisFrame = (dispatchState.accumulatedSamples == 0u);
			if (furnaceActive)
			{
				// Analytic 1-vertex furnace identity (SC-003): sun off, uniform white sky, exact albedo.
				dispatchState.maxBounces = 1u;
				dispatchState.maxDiffuseBounces = 1u;
				dispatchState.fireflyClampThreshold = 0.0f;
			}
			// Diagnostic (MGIP_REF_BOUNCES=n): run the reference with the same vertex budget as the
			// real-time kernels, so "the reference sees more transport" can be separated into "more
			// bounces" vs "different weighting at the same depth".
			if (const char* refBounceEnv = std::getenv("MGIP_REF_BOUNCES"); refBounceEnv != nullptr)
			{
				const uint32_t b = static_cast<uint32_t>(std::max(1, std::atoi(refBounceEnv)));
				dispatchState.maxBounces = b;
				dispatchState.maxDiffuseBounces = b;
			}
			if (!introFillReferenceConstants(in, dispatchState, m_rtReference->m_introReferenceConstants))
			{
				LOGI("[IntroRef] invalid constants (extent/camera); pass skipped");
				return false;
			}
			m_rtReference->m_introReferenceConstants.cameraPosition[3] = furnaceActive
				? (getRTGIFurnaceAlbedoOverride() >= 2u ? 2.0f : 1.0f)
				: 0.0f;

			const uint32_t frameSlot = context.frameIndex % static_cast<uint32_t>(std::size(m_rtReference->m_introRefSrvTables));
			const rhi::ArgumentTableHandle srvTable = m_rtReference->m_introRefSrvTables[frameSlot];
			const rhi::ArgumentTableHandle uavTable = m_rtReference->m_introRefUavTables[frameSlot];
			const rhi::ArgumentTableHandle smpTable = m_rtReference->m_introRefSamplerTables[frameSlot];
			const rhi::BufferHandle instances = getRTGIInstanceBuffer();
			const rhi::BufferHandle vertexArena = getRTGeometryVertexArena();
			const rhi::BufferHandle indexArena = getRTGeometryIndexArena();
			if (srvTable.isNull() || uavTable.isNull() || smpTable.isNull()
			    || instances.isNull() || vertexArena.isNull() || indexArena.isNull())
			{
				if (!loggedGuard) { loggedGuard = true; LOGI("[IntroRef] guard: handles srv=%d uav=%d smp=%d inst=%d vb=%d ib=%d", !srvTable.isNull(), !uavTable.isNull(), !smpTable.isNull(), !instances.isNull(), !vertexArena.isNull(), !indexArena.isNull()); }
				return false;
			}

			const rhi::BufferHandle materialBuffer = m_rays->scene.geometryMaterialDB.getMaterialBuffer();
			const auto bindlessTexViews = m_rays->scene.geometryMaterialDB.getBindlessTextureViews();
			// Diagnostic (MGIP_ALBEDO_TRACE=1): the reference's own material/texture visibility, to decide
			// whether both renderers shade secondary hits from the same albedo source.
			static const bool refAlbedoTrace = std::getenv("MGIP_ALBEDO_TRACE") != nullptr;
			if (refAlbedoTrace)
			{
				std::fprintf(stderr,
				             "[AlbedoTrace] ref frame=%llu texViews=%zu materialBufferNull=%d\n",
				             static_cast<unsigned long long>(context.frameNumber), bindlessTexViews.size(),
				             materialBuffer.isNull() ? 1 : 0);
			}
			const uint32_t texLimit = (!furnaceActive && !materialBuffer.isNull() && !bindlessTexViews.empty())
				? static_cast<uint32_t>(std::min<size_t>(
					bindlessTexViews.size(), GPUGeometryMaterialDB::kMaxBindlessMaterialTextures))
				: 0u;
			// Pack bindless texture count into the unused sunColor.w slot (keeps 128B ABI intact).
			m_rtReference->m_introReferenceConstants.sunColor[3] = materialBuffer.isNull() ? -1.f :
                static_cast<float>(texLimit + (!furnaceActive && m_rays->scene.geometryMaterialDB.hasTransmission() ? 65536u : 0u));
            // A negative sample block selects an independent center ray, without changing the ABI.
            if (output) m_rtReference->m_introReferenceConstants.params1[1] = -static_cast<float>(output);

			const rhi::TextureViewHandle envView = furnaceActive
				? getRTGIFurnaceEnvironmentView()
				: m_lightingFeature.iblEnvironmentView.isNull()
                    ? m_lightingFeature.iblResources.getDFGLUTView()
                    : m_lightingFeature.iblEnvironmentView;

			std::vector<rhi::ArgumentWrite> srvWrites;
			srvWrites.reserve(9u + texLimit);
			srvWrites.push_back({.binding = 0, .type = rhi::ArgumentType::accelerationStructure,
			                     .accelerationStructure = m_rays->scene.asManager.getTLAS()});
			srvWrites.push_back({.binding = 1, .type = rhi::ArgumentType::storageBuffer, .buffer = instances});
			srvWrites.push_back({.binding = 2, .type = rhi::ArgumentType::sampledTexture,
			                     .textureView = envView});
			// t3/t7 are the point/spot light lists the reference tracer samples for local-light NEE
			// (T008/FR-003). Previously t3 aliased the instance buffer as a placeholder, so the
			// reference mode silently ignored every point and spot light in the scene.
			const rhi::BufferHandle refPointLights = m_peerLighting.getRTGIPointLightBuffer(context.frameIndex);
			const rhi::BufferHandle refSpotLights = m_peerLighting.getRTGISpotLightBuffer(context.frameIndex);
			if (!refPointLights.isNull())
			{
				srvWrites.push_back({.binding = 3, .type = rhi::ArgumentType::storageBuffer,
				                     .buffer = refPointLights});
			}
			if (!refSpotLights.isNull())
			{
				srvWrites.push_back({.binding = 7, .type = rhi::ArgumentType::storageBuffer,
				                     .buffer = refSpotLights});
			}
			const rhi::BufferHandle emissiveBuffer = m_rays->scene.geometryMaterialDB.getEmissiveLightBuffer();
			if (!emissiveBuffer.isNull())
			{
				srvWrites.push_back({.binding = 9, .type = rhi::ArgumentType::storageBuffer,
				                     .buffer = emissiveBuffer});
			}
			srvWrites.push_back({.binding = 4, .type = rhi::ArgumentType::storageBuffer, .buffer = vertexArena});
			srvWrites.push_back({.binding = 5, .type = rhi::ArgumentType::storageBuffer, .buffer = indexArena});
			if (!materialBuffer.isNull())
			{
				srvWrites.push_back({.binding = 6, .type = rhi::ArgumentType::storageBuffer,
				                     .buffer = materialBuffer});
			}
			for (uint32_t i = 0u; i < texLimit; ++i)
			{
				if (!bindlessTexViews[i].isNull())
				{
					srvWrites.push_back({.binding = 16u, .arrayElement = i,
					                     .type = rhi::ArgumentType::sampledTexture,
					                     .textureView = bindlessTexViews[i]});
				}
			}
			const std::array<rhi::ArgumentWrite, 2> uavWrites{{
                {.binding = 0, .type = rhi::ArgumentType::storageTexture, .textureView = target.view()},
                {.binding = 1, .type = rhi::ArgumentType::storageBuffer,
                 .buffer = m_data.m_textureFeedback,.accessIntent=rhi::ArgumentAccessIntent::readWrite},
			}};
			// Keep the existing radiance filter for each scene representation.
			// Primary cutout tests must always match the raster material sampler.
			const auto materialSampler = m_assets.materialSampler();
			const auto linear = m_data.m_linearRepeatSamplerHandle;
			const auto coverage = materialSampler.isNull() ? linear : materialSampler;
			const auto radiance = m_rays->scene.pageDraws.empty() ? linear : coverage;
			const std::array<rhi::ArgumentWrite, 2> smpWrites{{
				{.binding = 0, .type = rhi::ArgumentType::sampler, .sampler = radiance},
				{.binding = 1, .type = rhi::ArgumentType::sampler, .sampler = coverage},
			}};
			device.updateArgumentTable(srvTable, srvWrites);
			device.updateArgumentTable(uavTable, uavWrites);
			device.updateArgumentTable(smpTable, smpWrites);

			m_rays->scene.asManager.bindResidency(*context.commandBuffer);
			rhi::ComputeEncoder* enc = context.commandBuffer->beginComputePass();
			enc->setPipeline(m_rtReference->m_introReferencePipeline);
			enc->setArgumentTable(0, srvTable);
			enc->setArgumentTable(1, uavTable);
			enc->setArgumentTable(2, smpTable);
			enc->setRootConstants(kPrimaryRootConstantsSlot,
			                      std::as_bytes(std::span{&m_rtReference->m_introReferenceConstants, 1}));
			enc->dispatch(rhi::DispatchDesc{(extent.width + 7u) / 8u, (extent.height + 7u) / 8u, 1u});
			context.commandBuffer->endEncoding();
		}

		// Composite the dedicated reference accumulator into the scene HDR target every frame
		// even after convergence. The graph owns HDR transitions. Only the private
		// accumulator needs explicit transitions here.
		const rhi::TextureHandle sceneHdr = m_sceneTargets.getSceneColorHdrImage();
		if (sceneHdr.isNull() || m_sceneTargets.getSceneColorHdrFormat() != rhi::TextureFormat::rgba16Sfloat)
		{
			if (!m_rtReference->m_introReferenceLogged)
			{
				m_rtReference->m_introReferenceLogged = true;
				LOGI("[IntroRef] composite skipped: scene HDR target missing or not rgba16Sfloat");
			}
			return false;
		}
		{
			const std::array<rhi::TextureBarrier, 1> toBlit{{
				{
					.texture = target.image(),
					.before = rhi::ResourceState::ShaderWrite,
					.after = rhi::ResourceState::TransferSrc,
					.range = colorRange,
				},
			}};
			context.commandBuffer->resourceBarrier(toBlit, {});

			rhi::ComputeEncoder* blitEncoder = context.commandBuffer->beginComputePass();
			rhi::TextureBlitDesc blit{};
			blit.srcTexture = target.image();
			blit.dstTexture = sceneHdr;
			blit.aspect = rhi::TextureAspect::color;
			blit.srcOffsets[1] = {static_cast<int32_t>(extent.width),
			                      static_cast<int32_t>(extent.height), 1};
			blit.dstOffsets[1] = {static_cast<int32_t>(extent.width),
			                      static_cast<int32_t>(extent.height), 1};
			blitEncoder->blitTexture(blit);
			context.commandBuffer->endEncoding();

			const std::array<rhi::TextureBarrier, 1> fromBlit{{
				{
					.texture = target.image(),
					.before = rhi::ResourceState::TransferSrc,
					.after = rhi::ResourceState::ShaderWrite,
					.range = colorRange,
				},
			}};
			context.commandBuffer->resourceBarrier(fromBlit, {});
		}

		if (shouldTrace)
		{
			if (!m_rtReference->m_introReferenceLogged)
			{
				m_rtReference->m_introReferenceLogged = true;
				LOGI("[IntroRef] first dispatch %ux%u bounces=%u target_samples=%u",
				     extent.width, extent.height,
				     m_reconstructionFeature.history.frame.reference.maxBounces,
				     m_reconstructionFeature.history.frame.reference.targetSamples);
			}
			if (m_reconstructionFeature.history.frame.reference.accumulatedSamples % 32u == 0u
			    || m_reconstructionFeature.history.frame.reference.converged())
			{
				LOGI("[IntroRef] samples=%u/%u viewport=%ux%u", m_reconstructionFeature.history.frame.reference.accumulatedSamples,
				     m_reconstructionFeature.history.frame.reference.targetSamples, extent.width, extent.height);
			}
		}
		if (std::getenv("MGIP_REF_REVISION_TRACE") != nullptr)
		{
			// Logged only after successful command encoding/composition; a skipped/invalid pass cannot
			// masquerade as a completed sample block. CPU command evidence, not GPU readback by itself.
			LOGI("[RefAccum] frame=%llu marker=%s time=%.6f revision=%llu light_key=%llu generation=%llu before=%u after=%u target=%u dispatch=%u restart=%u first_sample=%.0f overwrite=%.0f extent=%ux%u camera=(%.6f,%.6f,%.6f) forward=(%.6f,%.6f,%.6f) proj_y=%.6f",
			     static_cast<unsigned long long>(context.frameNumber), context.params->automationDebugMarker.c_str(),
			     context.params->timeSeconds, static_cast<unsigned long long>(revision),
			     static_cast<unsigned long long>(m_peerLighting.getLightContentKey()),
			     static_cast<unsigned long long>(publicationGeneration),
			     samplesBefore, m_reconstructionFeature.history.frame.reference.accumulatedSamples, m_reconstructionFeature.history.frame.reference.targetSamples,
			     shouldTrace ? 1u : 0u, restartRequested ? 1u : 0u,
			     shouldTrace ? m_rtReference->m_introReferenceConstants.params0[0] : -1.0f,
			     shouldTrace ? m_rtReference->m_introReferenceConstants.params0[3] : 0.0f, extent.width, extent.height,
			     camera.cameraPosition.x, camera.cameraPosition.y, camera.cameraPosition.z,
			     forward.x, forward.y, forward.z, camera.projection[1][1]);
		}
		return true;
	}

	bool IndirectLighting::sharcPairViewRequested() const
	{
		if (!m_rtReference || !m_rtReference->m_ptDebugQuadConfig.enabled || !m_policy.hybridTelemetry.isReady()
			|| !m_policy.introSchedule.runs(IntroPass::UnifiedIndirect))
			return false;
		const auto& modes = m_rtReference->m_ptDebugQuadConfig.quadrantModes;
		return std::any_of(modes.begin(), modes.end(), [](uint32_t mode)
		{
			return mode >= SHARC_PAIR_MODE_FIRST && mode <= SHARC_PAIR_MODE_LAST;
		});
	}

	void IndirectLighting::setPTDebugQuadConfig(const PTDebugQuadConfig& config)
	{
		if (!m_rtReference)
			m_rtReference = std::make_unique<ReferenceResources>(m_submission, m_reconstructionFeature, m_peerUi.m_imguiHost);
		m_rtReference->m_ptDebugQuadConfig = config;
		m_policy.referenceDebugGuides = config.enabled;
		if (m_rtReference->m_ptDebugQuadConfig.enabled && m_submission.hasRHIDevice())
		{
			const rhi::Extent2D ext = m_sceneTargets.getDisplayExtent();
			if (ext.width >= 2u && ext.height >= 2u
			    && (!m_rtReference->m_ptDebugQuadReady
			        || m_rtReference->m_ptDebugQuadExtent.width != std::max(2u, ext.width & ~1u)
			        || m_rtReference->m_ptDebugQuadExtent.height != std::max(2u, ext.height & ~1u)))
			{
				if (m_rtReference->initPTDebugQuadResources())
				{
					(void)m_rtReference->ensurePTDebugQuadTarget(ext, [this] { m_peerScene.waitForIdle(); });
				}
			}
		}
	}

	void IndirectLighting::recordPTDebugQuad(const PassContext& context)
	{
		if (!m_rtReference || !m_rtReference->m_ptDebugQuadConfig.enabled || context.commandBuffer == nullptr || context.params == nullptr)
		{
			return;
		}
		const RenderFrameTargets* frameTargets = context.params->frameTargets;
		if (frameTargets == nullptr || frameTargets->surface.sceneDepthView.isNull()
		    || frameTargets->surface.gbufferViews[0].isNull() || frameTargets->surface.gbufferViews[1].isNull())
		{
			return;
		}
		if (!m_rtReference->m_ptDebugQuadReady && !m_rtReference->initPTDebugQuadResources())
		{
			return;
		}
		if (m_rtReference->m_ptDebugQuadImage.isNull() || m_rtReference->m_ptDebugQuadView.isNull()
		    || m_rtReference->m_ptDebugQuadExtent.width < 2u || m_rtReference->m_ptDebugQuadExtent.height < 2u)
		{
			if (!m_rtReference->ensurePTDebugQuadTarget(m_sceneTargets.getDisplayExtent(), [this] { m_peerScene.waitForIdle(); }))
			{
				return;
			}
		}

		const uint32_t atlasWidth = m_rtReference->m_ptDebugQuadExtent.width;
		const uint32_t atlasHeight = m_rtReference->m_ptDebugQuadExtent.height;
		const rhi::TextureSubresourceRange colorRange{
			.aspect = rhi::TextureAspect::color,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1,
		};
		if (!m_rtReference->m_ptDebugQuadLayoutInitialized)
		{
			const rhi::TextureBarrier initBarrier{
				.texture = m_rtReference->m_ptDebugQuadImage,
				.before = rhi::ResourceState::Undefined,
				.after = rhi::ResourceState::General,
				.range = colorRange,
			};
			context.commandBuffer->resourceBarrier(std::span{&initBarrier, 1}, {});
			m_rtReference->m_ptDebugQuadLayoutInitialized = true;
		}

		const uint32_t slot = context.frameIndex % static_cast<uint32_t>(m_rtReference->m_ptDebugQuadTables.size());
		const rhi::ArgumentTableHandle table = m_rtReference->m_ptDebugQuadTables[slot];
		if (table.isNull())
		{
			return;
		}

		const rhi::TextureViewHandle fallbackColor = frameTargets->surface.gbufferViews[0];
		const rhi::TextureViewHandle giView = !m_reconstructionFeature.targets.rtgiDiffuseResolvedView.isNull()
			? m_reconstructionFeature.targets.rtgiDiffuseResolvedView : fallbackColor;
		const rhi::TextureViewHandle reflView = !m_reconstructionFeature.targets.rtReflectionResolvedView.isNull()
			? m_reconstructionFeature.targets.rtReflectionResolvedView : fallbackColor;
		const rhi::TextureViewHandle directView = !(m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectDiffuseResolvedView() : rhi::TextureViewHandle{}).isNull()
			? (m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectDiffuseResolvedView() : rhi::TextureViewHandle{}) : fallbackColor;
		const rhi::TextureViewHandle velView = !frameTargets->temporal.velocityView.isNull()
			? frameTargets->temporal.velocityView : fallbackColor;
		const rhi::TextureViewHandle directSpecView =
			!(m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectSpecularResolvedView() : rhi::TextureViewHandle{}).isNull()
				? (m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectSpecularResolvedView() : rhi::TextureViewHandle{}) : fallbackColor;
		const rhi::TextureViewHandle sceneHdrView = !frameTargets->surface.sceneColorHdrView.isNull()
			? frameTargets->surface.sceneColorHdrView : fallbackColor;

		if (context.transientAllocator == nullptr || !context.cameraAllocValid)
		{
			return;
		}
		// SHaRC Cache viz (feature 002 T028): bind the live cache buffers when the cache exists.
		// When it does not (Reference mode / SHaRC disabled) the quadrant reports "inactive" via
		// the signal mask, so the tables still need *some* valid storage buffer to stay legal.
		const rhi::BufferHandle fallbackBuf = context.transientAllocator->getBufferHandle();
		const bool sharcVizReady = m_radianceCacheFeature.sharcRenderer.isReady();
		const rhi::BufferHandle sharcHashBuf = sharcVizReady
			? m_radianceCacheFeature.sharcRenderer.getHashEntriesBuffer() : fallbackBuf;
		const rhi::BufferHandle sharcResolvedBuf = sharcVizReady
			? m_radianceCacheFeature.sharcRenderer.getResolvedBuffer() : fallbackBuf;
		const float sharcSceneScale = sharcVizReady
			? std::max(m_radianceCacheFeature.sharcRenderer.state().sceneScale, 0.05f) : 1.0f;

		const rhi::TextureViewHandle giRawView = !m_policy.targets.rtgiDiffuseRawView.isNull()
			? m_policy.targets.rtgiDiffuseRawView : fallbackColor;
		const rhi::TextureViewHandle reflRawView = !m_policy.targets.rtReflectionRawView.isNull()
			? m_policy.targets.rtReflectionRawView : fallbackColor;
		const rhi::TextureViewHandle rtaoView = !(m_rays ? m_rays->passes.stochasticDirectLightFeature.getRTAOResolvedView() : rhi::TextureViewHandle{}).isNull()
			? (m_rays ? m_rays->passes.stochasticDirectLightFeature.getRTAOResolvedView() : rhi::TextureViewHandle{}) : fallbackColor;
		const bool refAccumValid = !m_rtReference->m_introReferenceTarget.view().isNull()
			&& m_reconstructionFeature.history.frame.reference.accumulatedSamples > 0u;
		const rhi::TextureViewHandle refView = refAccumValid
			? m_rtReference->m_introReferenceTarget.view() : fallbackColor;

		// Local analytic light lists for DebugView modes 21..23 (T008/FR-003). When a list is empty the
		// shader's own count guard keeps the mode inactive, so a null buffer never dereferences.
		const rhi::BufferHandle debugPointLights = m_peerLighting.getRTGIPointLightBuffer(context.frameIndex);
		const rhi::BufferHandle debugSpotLights = m_peerLighting.getRTGISpotLightBuffer(context.frameIndex);
		const rhi::BufferHandle debugLightFallback = debugPointLights.isNull()
			? (debugSpotLights.isNull() ? getRTGIInstanceBuffer() : debugSpotLights)
			: debugPointLights;

		const std::array<rhi::ArgumentWrite, 20> writes{{
			{.binding = 0, .type = rhi::ArgumentType::storageTexture, .textureView = m_rtReference->m_ptDebugQuadView},
			{.binding = 1, .type = rhi::ArgumentType::sampledTexture, .textureView = frameTargets->surface.sceneDepthView},
			{.binding = 2, .type = rhi::ArgumentType::sampledTexture, .textureView = frameTargets->surface.gbufferViews[0]},
			{.binding = 3, .type = rhi::ArgumentType::sampledTexture, .textureView = frameTargets->surface.gbufferViews[1]},
			{.binding = 4, .type = rhi::ArgumentType::sampledTexture, .textureView = giView,
			 .accessIntent = !m_reconstructionFeature.targets.rtgiDiffuseResolvedView.isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 5, .type = rhi::ArgumentType::sampledTexture, .textureView = reflView,
			 .accessIntent = !m_reconstructionFeature.targets.rtReflectionResolvedView.isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 6, .type = rhi::ArgumentType::sampledTexture, .textureView = directView,
			 .accessIntent = !(m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectDiffuseResolvedView() : rhi::TextureViewHandle{}).isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 7, .type = rhi::ArgumentType::sampledTexture, .textureView = velView},
			{.binding = 8, .type = rhi::ArgumentType::sampledTexture, .textureView = directSpecView,
			 .accessIntent = !(m_rays ? m_rays->passes.stochasticDirectLightFeature.getDirectSpecularResolvedView() : rhi::TextureViewHandle{}).isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			// Scene HDR is restored to ShaderRead by the Reference composite / lighting pass, so it is a
			// plain sampled read here.
			{.binding = 9,  .type = rhi::ArgumentType::sampledTexture, .textureView = sceneHdrView},
			{.binding = 10, .type = rhi::ArgumentType::storageBuffer,  .buffer = sharcHashBuf},
			{.binding = 11, .type = rhi::ArgumentType::storageBuffer,  .buffer = sharcResolvedBuf},
			{.binding = 12, .type = rhi::ArgumentType::uniformBuffer,
			 .buffer = context.transientAllocator->getBufferHandle(),
			 .offset = context.cameraAlloc.offset,
			 .size = sizeof(shaderio::CameraUniforms)},
			{.binding = 13, .type = rhi::ArgumentType::sampledTexture, .textureView = giRawView,
			 .accessIntent = !m_policy.targets.rtgiDiffuseRawView.isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 14, .type = rhi::ArgumentType::sampledTexture, .textureView = reflRawView,
			 .accessIntent = !m_policy.targets.rtReflectionRawView.isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 15, .type = rhi::ArgumentType::sampledTexture, .textureView = rtaoView,
			 .accessIntent = !(m_rays ? m_rays->passes.stochasticDirectLightFeature.getRTAOResolvedView() : rhi::TextureViewHandle{}).isNull()
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 16, .type = rhi::ArgumentType::sampledTexture, .textureView = refView,
			 .accessIntent = refAccumValid
				 ? rhi::ArgumentAccessIntent::readWrite : rhi::ArgumentAccessIntent::sampledRead},
			{.binding = 18, .type = rhi::ArgumentType::storageBuffer,
			 .buffer = !debugPointLights.isNull() ? debugPointLights : debugLightFallback},
			{.binding = 19, .type = rhi::ArgumentType::storageBuffer,
			 .buffer = !debugSpotLights.isNull() ? debugSpotLights : debugLightFallback},
			{.binding = 20, .type = rhi::ArgumentType::storageBuffer,
			 .buffer = m_policy.hybridTelemetry.isReady() ? m_policy.hybridTelemetry.getCounterBuffer() : debugLightFallback},
		}};
		m_submission.getRHIDevice().updateArgumentTable(table, writes);

		float nearPlane = 0.1f;
		if (context.params->cameraUniforms != nullptr)
		{
			const float projA = context.params->cameraUniforms->projection[2][2];
			const float projB = context.params->cameraUniforms->projection[3][2];
			if (std::abs(projA + 1.0f) > 1e-5f)
			{
				nearPlane = std::max(std::abs(projB / (projA + 1.0f)), 0.01f);
			}
		}

		// Unjitter offset in framebuffer UV so pre-TAA GBuffer debug quadrants stay steady
		// even in Realtime modes when TAA Halton jitter is active.
		const float jitterUvX = -m_reconstructionFeature.history.frame.currentTAAJitterUv.x;
		const float jitterUvY = (m_submission.getRHIDevice().getBackendInfo().type == rhi::BackendType::vulkan)
			? -m_reconstructionFeature.history.frame.currentTAAJitterUv.y
			: m_reconstructionFeature.history.frame.currentTAAJitterUv.y;

		glm::vec4 csmSplits(12.0f, 28.0f, 55.0f, 100.0f);
		if (const shaderio::ShadowUniforms* shadowData = m_peerLighting.getCSMShadowResources().getShadowUniformsData();
		    shadowData != nullptr && shadowData->cascadeSplitDistances.x > 0.0f)
		{
			const auto& sd = shadowData->cascadeSplitDistances;
			csmSplits = glm::vec4(sd.x, sd.y, sd.z, sd.w);
		}
		const uint32_t effectiveLayout = m_rtReference->m_ptDebugQuadConfig.layout == DebugViewportLayout::Off
			? static_cast<uint32_t>(DebugViewportLayout::FiveWayInset)
			: static_cast<uint32_t>(m_rtReference->m_ptDebugQuadConfig.layout);

		// Upper bound of the local light range window, so the "nearest light distance" view can
		// normalise its range bands against the scene instead of a hardcoded constant.
		float debugLocalLightMaxRange = 1.0f;
		if (context.params->sceneLights.size() > 0u)
		{
			for (const SceneLight& light : context.params->sceneLights)
			{
				if (light.enabled)
				{
					debugLocalLightMaxRange = std::max(debugLocalLightMaxRange, light.range);
				}
			}
		}

		struct PTDebugQuadPush
		{
			glm::vec4 params0;
			glm::vec4 params1;
			glm::vec4 params2;
			glm::vec4 params3;
			glm::vec4 params4;
			glm::vec4 params5;
		} push{
			.params0 = glm::vec4(static_cast<float>(atlasWidth), static_cast<float>(atlasHeight),
			                     nearPlane, std::max(m_rtReference->m_ptDebugQuadConfig.exposure, 0.05f)),
			.params1 = glm::vec4(static_cast<float>(m_rtReference->m_ptDebugQuadConfig.quadrantModes[0]),
			                     static_cast<float>(m_rtReference->m_ptDebugQuadConfig.quadrantModes[1]),
			                     static_cast<float>(m_rtReference->m_ptDebugQuadConfig.quadrantModes[2]),
			                     static_cast<float>(m_rtReference->m_ptDebugQuadConfig.quadrantModes[3])),
			.params2 = glm::vec4(jitterUvX, jitterUvY,
			                     static_cast<float>(getActivePTDebugSignalMask()),
			                     sharcSceneScale),
			.params3 = csmSplits,
			.params4 = glm::vec4(static_cast<float>(effectiveLayout),
			                     std::clamp(m_rtReference->m_ptDebugQuadConfig.wipePosition, 0.0f, 1.0f),
			                     std::clamp(m_rtReference->m_ptDebugQuadConfig.diffGain, 0.5f, 20.0f),
			                     0.0f),
			.params5 = glm::vec4(static_cast<float>(m_peerLighting.getActivePointLightCount()),
			                     static_cast<float>(m_lightingFeature.lightResources.getActiveSpotLightCount()),
			                     debugLocalLightMaxRange,
			                     0.0f),
		};

		context.commandBuffer->beginEvent("PTDebugQuad");
		rhi::ComputeEncoder* enc = context.commandBuffer->beginComputePass();
		enc->setPipeline(m_rtReference->m_ptDebugQuadPipeline);
		enc->setArgumentTable(0, table);
		enc->setRootConstants(kPrimaryRootConstantsSlot, std::as_bytes(std::span{&push, 1}));
		enc->dispatch(rhi::DispatchDesc{(atlasWidth + 7u) / 8u, (atlasHeight + 7u) / 8u, 1u});
		context.commandBuffer->endEncoding();
		context.commandBuffer->barrier(rhi::StageFlags::compute, rhi::StageFlags::fragmentShader,
		                               rhi::HazardFlags::textureWrites);
		context.commandBuffer->endEvent();
	}
}
