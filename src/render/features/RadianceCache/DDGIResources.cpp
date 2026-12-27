#include "../../frame/FrameOperations.h"
#include "../../../core/ProfilerMarkers.h"
#include "../../gpu_scene/SceneUploadMath.h"
#include "../../../loader/GltfLoader.h"
#include "../../../loader/SDFLoader.h"
#include "../../gpu_scene/SceneUploadPlan.h"
#include "../../gpu_scene/MeshSDFQuality.h"
#include "../../resources/UploadUtils.h"
#include "../../view/ClipSpaceConvention.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <utility>

namespace demo
{
	void IndirectLighting::initFlaxDDGIResources()
	{
		VKDEMO_CPU_SCOPE("Renderer.InitFlaxDDGI");
		if (!isFlaxStyleDDGIRequested()) return;
		// RTGI replaces the Flax probe chain (and its surface atlas); skip init.
		if (isRTGIEnabled()) return;

		m_peerScene.waitForIdle();

		const DDGIConfig& config = getDDGIConfig();
		// HMobile starts without a volume. Allocate one only on an explicit
		// switch to the legacy SDF tracer or its comparison kernel.
		auto& sdf = m_radianceCacheFeature.globalSDFPass;
		if (!config.usesHardwareProbes() && sdf && sdf->getVolume().sdfTexture.isNull())
			sdf->initResources(m_submission.getRHIDevice(), m_submission.getFrameResourceCount());
		const auto cascadeCount = m_radianceCacheFeature.initializeProbes(
			m_submission.getRHIDevice(), config);
		syncFlaxDDGIPassBindings();
		m_radianceCacheFeature.flaxDDGIPass->initResources(
			m_submission.getRHIDevice(), m_submission.getFrameResourceCount());
		if (m_debugDrawFeature.ddgiDebugPass != nullptr)
		{
			syncDDGIDebugPassBindings();
			m_debugDrawFeature.ddgiDebugPass->initResources(
				m_submission.getRHIDevice(), m_submission.getFrameResourceCount());
		}
		if (m_radianceCacheFeature.ddgiMeshSDFLoaded && m_radianceCacheFeature.globalSDFPass != nullptr)
		{
			m_radianceCacheFeature.globalSDFPass->setMeshSDFList(&m_radianceCacheFeature.ddgiMeshSDFEntry, 1u);
		}

		m_radianceCacheFeature.flaxDDGICascades.clear();
		syncDDGIDebugPassBindings();
		m_radianceCacheFeature.flaxCascadeFrameCounters.assign(cascadeCount, 0u);
		m_radianceCacheFeature.flaxLastCameraPosition = glm::vec3(0.0f);
		m_radianceCacheFeature.flaxCascadesNeedUpdate = true;
		const auto& ppc = m_radianceCacheFeature.flaxDDGIResources.getProbesPerCascade();
		LOGI("Flax DDGI R1: %u cascades, probes=[%s], atlas=%s",
		     cascadeCount,
		     [&]() { std::string s; for (auto& p : ppc) s += std::to_string(p.x)+"x"+std::to_string(p.y)+"x"+std::to_string(p.z)+" "; return s; }().c_str(),
		     config.enableGlobalSurfaceAtlas ? "yes" : "no");
	}

	glm::vec3 IndirectLighting::computeFlaxCoverageCenter(const glm::vec3& cameraPosition) const
	{
		glm::vec3 coverageBoundsMin{};
		glm::vec3 coverageBoundsMax{};
		bool coverageBoundsValid = false;
		// Runtime scene bounds include the current glTF node hierarchy transforms.
		// Baked SDF bounds are static and are only a fallback when no scene is active.
		if (m_data.m_sceneView.sceneBoundsValid)
		{
			coverageBoundsMin = m_data.m_sceneView.sceneBoundsMin;
			coverageBoundsMax = m_data.m_sceneView.sceneBoundsMax;
			coverageBoundsValid = true;
		}
		else if (m_radianceCacheFeature.globalSDFPass != nullptr && m_radianceCacheFeature.globalSDFPass->getVolume().resolution > 0u)
		{
			coverageBoundsMin = m_radianceCacheFeature.globalSDFPass->getVolume().worldBoundsMin;
			coverageBoundsMax = m_radianceCacheFeature.globalSDFPass->getVolume().worldBoundsMax;
			coverageBoundsValid = true;
		}
		if (!coverageBoundsValid)
		{
			return cameraPosition;
		}

		const DDGIConfig& config = getDDGIConfig();
		const float coverageRadius = std::max(config.giDistance, config.probeSpacing);
		const auto& probesPerCascade = m_radianceCacheFeature.flaxDDGIResources.getProbesPerCascade();
		glm::vec3 coverageHalfExtent(coverageRadius);
		if (!probesPerCascade.empty())
		{
			const glm::vec3 probeIntervals =
				glm::max(glm::vec3(probesPerCascade.front()) - glm::vec3(1.0f), glm::vec3(0.0f));
			coverageHalfExtent = probeIntervals * config.probeSpacing * 0.5f;
		}

		const glm::vec3 sceneBoundsCenter =
			(coverageBoundsMin + coverageBoundsMax) * 0.5f;
		const glm::vec3 sceneHalfExtent =
			(coverageBoundsMax - coverageBoundsMin) * 0.5f;
		const bool compactSceneFits = glm::all(glm::lessThanEqual(sceneHalfExtent, coverageHalfExtent));
		if (compactSceneFits)
		{
			const glm::vec3 minimumCenter = coverageBoundsMax - coverageHalfExtent;
			const glm::vec3 maximumCenter = coverageBoundsMin + coverageHalfExtent;
			const glm::vec3 minimumGridCenter =
				glm::ceil(minimumCenter / config.probeSpacing) * config.probeSpacing;
			const glm::vec3 maximumGridCenter =
				glm::floor(maximumCenter / config.probeSpacing) * config.probeSpacing;
			if (glm::all(glm::lessThanEqual(minimumGridCenter, maximumGridCenter)))
			{
				const glm::vec3 preferredGridCenter =
					glm::round(cameraPosition / config.probeSpacing) * config.probeSpacing;
				return glm::clamp(
					preferredGridCenter, minimumGridCenter, maximumGridCenter);
			}
			return glm::clamp(cameraPosition, minimumCenter, maximumCenter);
		}

		const bool cameraInsideCoverageBounds =
			glm::all(glm::greaterThanEqual(cameraPosition, coverageBoundsMin))
			&& glm::all(glm::lessThanEqual(cameraPosition, coverageBoundsMax));
		if (cameraInsideCoverageBounds)
		{
			return cameraPosition;
		}

		const glm::vec3 cameraContainmentHalfExtent = glm::max(
			coverageHalfExtent - glm::vec3(config.probeSpacing),
			glm::vec3(config.probeSpacing));
		return glm::clamp(
			sceneBoundsCenter,
			cameraPosition - cameraContainmentHalfExtent,
			cameraPosition + cameraContainmentHalfExtent);
	}

	void IndirectLighting::updateFlaxCascadeScheduling(const glm::vec3& cameraPos)
	{
		if (m_radianceCacheFeature.flaxDDGIResources.isInitialized() &&
		    m_radianceCacheFeature.flaxDDGIResources.getCascadeCount())
			m_radianceCacheFeature.updateCascades(cameraPos, computeFlaxCoverageCenter(cameraPos));
	}

	void IndirectLighting::disarmFlaxSingleStep()
{
  DDGIConfig config = getDDGIConfig();
  config.flaxGISingleStep = false;
  config.flaxGIFreeze = true; // re-freeze after single step
  setEditableDDGIConfig(config);
}

void IndirectLighting::rebuildSurfaceAtlasObjects()
{
	auto& dataManager = m_radianceCacheFeature.surfaceAtlasResources.getDataManager();
	if (dataManager.getFrameIndex() == 0)
	{
		// First registration: iterate all scene objects
		const auto& meshPool = m_geometryFeature.sceneMeshPool;
		for (const auto& [meshKey, objectHandle] : m_scene.draws.objectHandleByMeshHandle)
		{
			// Unpack mesh key: generation in high 32, index in low 32
			const MeshHandle meshHandle{static_cast<uint32_t>(meshKey & 0xFFFFFFFFu), static_cast<uint32_t>(meshKey >> 32u)};
			const MeshRecord* meshRecord = meshPool.tryGet(meshHandle);
			if (!meshRecord) continue;

			// Only register opaque static meshes (skip transparent, alpha-tested)
			if (meshRecord->alphaMode != shaderio::LAlphaOpaque) continue;

			GlobalSurfaceAtlasObject obj{};
			obj.key = makeSurfaceAtlasObjectKey(objectHandle.index, static_cast<uint32_t>(meshKey & 0xFFFFFFFFu));
			obj.meshIndex = static_cast<uint32_t>(meshKey & 0xFFFFFFFFu);
			obj.materialIndex = meshRecord->materialIndex >= 0
				? static_cast<uint32_t>(meshRecord->materialIndex) : 0u;
			obj.boundsMin = meshRecord->worldBoundsCenter - glm::vec3(meshRecord->worldBoundsRadius);
			obj.boundsMax = meshRecord->worldBoundsCenter + glm::vec3(meshRecord->worldBoundsRadius);
			obj.boundsCenter = meshRecord->worldBoundsCenter;
			obj.boundsRadius = meshRecord->worldBoundsRadius;
			obj.transform = meshRecord->transform;
			obj.visible = true;
			obj.participates = true;
			obj.dirty = true;
			obj.lastSeenFrame = dataManager.getFrameIndex();

			dataManager.registerObject(obj);
		}
	}
	else
	{
		// Subsequent frames: mark all objects as seen
		dataManager.advanceFrame();
		dataManager.markAllSeen();
	}

	// Pack to buffer and upload to GPU
	if (dataManager.packToBuffer())
	{
		const auto& objectFloats = dataManager.getObjectBuffer();
		const auto& objectList = dataManager.getObjectList();
		if (!objectFloats.empty())
		{
			// Upload objects buffer
			rhi::BufferHandle objectsBuf = m_radianceCacheFeature.surfaceAtlasResources.getObjectsBuffer();
			// Upload objects list
			rhi::BufferHandle objectsListBuf = m_radianceCacheFeature.surfaceAtlasResources.getObjectsListBuffer();
			// For now, use immediate upload via render device
			// In production, this would be a batched upload
		}

		// Zero out chunks buffer before culling pass
		rhi::BufferHandle chunksBuf = m_radianceCacheFeature.surfaceAtlasResources.getChunksBuffer();
	}

	LOGI("Surface Atlas: %u objects, %u tiles",
	     dataManager.getObjectCount(), dataManager.getTileCount());
}

	void IndirectLighting::shutdownFlaxDDGIResources()
	{
		m_peerScene.waitForIdle();
		if (m_debugDrawFeature.ddgiDebugPass != nullptr)
		{
			m_debugDrawFeature.ddgiDebugPass->shutdownResources();
			m_debugDrawFeature.ddgiDebugPass->setDataView({});
		}
		m_radianceCacheFeature.shutdownProbes();
	}

	void IndirectLighting::initDDGIResources()
	{
		VKDEMO_CPU_SCOPE("Renderer.InitDDGI");
		initFlaxDDGIResources();
	}

	void IndirectLighting::shutdownDDGIResources()
	{
		VKDEMO_CPU_SCOPE("Renderer.ShutdownDDGI");
		shutdownFlaxDDGIResources();
		m_radianceCacheFeature.ddgiConfig.gridDims = glm::uvec3(0u);
	}

	void IndirectLighting::setDDGIEnabled(bool enabled)
	{
		if (m_radianceCacheFeature.ddgiConfig.enabled == enabled)
		{
			return;
		}

		m_radianceCacheFeature.ddgiConfig.enabled = enabled;
		if (enabled)
		{
			initFlaxDDGIResources();
		}
		else
		{
			m_peerScene.waitForIdle();
			shutdownDDGIResources();
		}
	}

	void IndirectLighting::setEditableDDGIConfig(const DDGIConfig& config)
	{
		const DDGIConfig previousConfig = m_radianceCacheFeature.ddgiConfig;
		const bool wasEnabled = previousConfig.enabled;
		const bool willBeEnabled = config.enabled;
		const bool requiresResourceReset =
			previousConfig.usesHardwareProbes() != config.usesHardwareProbes() ||
			previousConfig.probeSpacing != config.probeSpacing ||
			previousConfig.maxDistance != config.maxDistance ||
			previousConfig.ddgiGamma != config.ddgiGamma ||
			previousConfig.irradianceTexelSize != config.irradianceTexelSize ||
			previousConfig.depthTexelSize != config.depthTexelSize ||
			previousConfig.raysPerProbe != config.raysPerProbe ||
			previousConfig.maxCascades != config.maxCascades ||
			previousConfig.giDistance != config.giDistance ||
			previousConfig.enableGlobalSurfaceAtlas != config.enableGlobalSurfaceAtlas ||
			previousConfig.surfaceAtlasResolution != config.surfaceAtlasResolution ||
			previousConfig.surfaceAtlasTileResolution != config.surfaceAtlasTileResolution ||
			previousConfig.surfaceAtlasCoverageDistance != config.surfaceAtlasCoverageDistance;
		const bool wasRayTracing =
			previousConfig.rtgiEnabled || previousConfig.hybridRTDirectLightingEnabled
			|| previousConfig.rtaoEnabled || previousConfig.flaxGIHardwareRayTracing;
		const bool willRayTracing =
			config.rtgiEnabled || config.hybridRTDirectLightingEnabled
			|| config.rtaoEnabled || config.flaxGIHardwareRayTracing;

		m_radianceCacheFeature.ddgiConfig = config;

		// A ray tracing feature just turned on in a live session. The scene acceleration
		// structure is only built when RT is requested (rebuildRayTracingScene gating), so
		// build it here on the off -> on transition instead of paying that cost up front.
		if (m_data.m_useHybridGraph && !wasRayTracing && willRayTracing && m_submission.hasRHIDevice()
			&& m_submission.getRHIDevice().getBackendInfo().type == rhi::BackendType::metal
			&& (!m_rays || !m_rays->scene.asManager.isValid()))
		{
			if (!m_scene.sceneDrawRecords.empty())
			{
				rebuildRayTracingScene(
					m_scene.upload.active != nullptr ? *m_scene.upload.active : m_scene.upload.storage,
					"acceleration structure");
			}
		}

		if (wasEnabled && !willBeEnabled)
		{
			m_peerScene.waitForIdle();
			shutdownDDGIResources();
			return;
		}
		if (!wasEnabled && willBeEnabled)
		{
			initFlaxDDGIResources();
		}
		else if (wasEnabled && willBeEnabled && requiresResourceReset)
		{
			m_peerScene.waitForIdle();
			shutdownDDGIResources();
			initFlaxDDGIResources();
		}
		else if (willBeEnabled && config.usesHardwareProbes() &&
		         previousConfig.hardwareProbeMultiBounce != config.hardwareProbeMultiBounce)
		{
			m_radianceCacheFeature.resetProbes();
		}
	}

	void IndirectLighting::resetDDGIHistory()
	{
		if (!isDDGIProbeDataPathEnabled())
		{
			m_reconstructionFeature.history.frame.temporalFrameCounter = 0;
			m_reconstructionFeature.history.resetDenoise();
			return;
		}

		m_peerScene.waitForIdle();
		shutdownDDGIResources();
		m_reconstructionFeature.history.frame.temporalFrameCounter = 0;
		m_reconstructionFeature.history.resetDenoise();
		initFlaxDDGIResources();
		if (m_radianceCacheFeature.ddgiMeshSDFLoaded && m_radianceCacheFeature.globalSDFPass != nullptr)
		{
			m_radianceCacheFeature.globalSDFPass->setMeshSDFList(&m_radianceCacheFeature.ddgiMeshSDFEntry, 1u);
		}
	}

	FlaxGIDebugStatus IndirectLighting::getFlaxGIDebugStatus() const
	{
		FlaxGIDebugStatus status{};
		const DDGIConfig& config = getDDGIConfig();
		status.ddgiEnabled = config.enabled;
		status.flaxRequested = config.enabled;
		status.meshSDFLoaded = m_radianceCacheFeature.ddgiMeshSDFLoaded;
		status.temporalFrameCounter = m_reconstructionFeature.history.frame.temporalFrameCounter;

		status.globalSDFPassReady = m_radianceCacheFeature.globalSDFPass != nullptr;
		if (m_radianceCacheFeature.globalSDFPass != nullptr)
		{
			const GlobalSDFVolume& volume = m_radianceCacheFeature.globalSDFPass->getVolume();
			status.globalSDFVolumeReady = !volume.sdfTexture.isNull() && !volume.albedoTexture.isNull()
				&& volume.resolution > 0u;
			status.globalSDFMeshCount = m_radianceCacheFeature.globalSDFPass->getMeshSDFCount();
			status.globalSDFBoundsMin = volume.worldBoundsMin;
			status.globalSDFBoundsMax = volume.worldBoundsMax;
			status.globalSDFResolution = volume.resolution;
		}

		status.flaxResourcesReady = m_radianceCacheFeature.flaxDDGIResources.isInitialized();
		status.flaxCascadeCount = m_radianceCacheFeature.flaxDDGIResources.getCascadeCount();
		const FlaxGIOutputSelection output = getFlaxDDGIPublishedOutputSelection();
		status.flaxOutputReady = status.flaxRequested && output.valid;
		status.flaxOutputParity = output.parity;
			const auto& ppc = m_radianceCacheFeature.flaxDDGIResources.getProbesPerCascade();
			status.flaxProbesPerCascade = ppc.empty() ? glm::uvec3(0u) : ppc[0];

		status.surfaceAtlasRequested = config.enabled && config.enableGlobalSurfaceAtlas;
		status.surfaceAtlasReady = m_radianceCacheFeature.surfaceAtlasResources.isInitialized();
		if (m_radianceCacheFeature.surfaceAtlasResources.isInitialized())
		{
			const GlobalSurfaceAtlasDataManager& dataManager = m_radianceCacheFeature.surfaceAtlasResources.getDataManager();
			status.surfaceAtlasObjects = dataManager.getObjectCount();
			status.surfaceAtlasDirtyObjects = dataManager.getDirtyObjectCount();
			status.surfaceAtlasTiles = dataManager.getTileCount();
		}
		return status;
	}

	FlaxGIDebugSnapshot IndirectLighting::getFlaxGIDebugSnapshot() const
	{
		FlaxGIDebugSnapshot snapshot = m_radianceCacheFeature.flaxDDGIPass != nullptr
			? m_radianceCacheFeature.flaxDDGIPass->getDebugSnapshot() : FlaxGIDebugSnapshot{};
		const FlaxGIDebugStatus readiness = getFlaxGIDebugStatus();
		const uint64_t frame = m_reconstructionFeature.history.frame.temporalFrameCounter;
		const auto setStage = [&](FlaxGIDebugStage stage, FlaxGIDebugStageState state,
		                          std::string_view reason = {})
		{
			FlaxGIDebugStageStatus& status = snapshot.stages[static_cast<size_t>(stage)];
			status.state = state;
			status.lastExecutedFrame = frame;
			status.reason = reason;
		};

		if (getDDGIConfig().usesHardwareProbes())
		{
			for (auto stage : {FlaxGIDebugStage::meshSDFInput, FlaxGIDebugStage::globalSDF, FlaxGIDebugStage::surfaceAtlas})
				setStage(stage, FlaxGIDebugStageState::disabled, "Hardware probes use the GPU scene");
		}
		else
		{
			setStage(FlaxGIDebugStage::meshSDFInput,
			         readiness.meshSDFLoaded ? FlaxGIDebugStageState::valid
			                                 : FlaxGIDebugStageState::blocked,
			         readiness.meshSDFLoaded ? std::string_view{}
			                                 : std::string_view{"Load a mesh SDF before running FlaxGI"});
			setStage(FlaxGIDebugStage::globalSDF,
			         readiness.globalSDFVolumeReady ? FlaxGIDebugStageState::valid
			                                         : FlaxGIDebugStageState::blocked,
			         readiness.globalSDFVolumeReady ? std::string_view{}
			                                         : std::string_view{"Global SDF volume is unavailable"});
			setStage(FlaxGIDebugStage::surfaceAtlas, FlaxGIDebugStageState::notImplemented,
			         "Raster pass is a skeleton and trace sampling is disabled");
		}
		setStage(FlaxGIDebugStage::cascadeLayout,
		         readiness.flaxResourcesReady ? FlaxGIDebugStageState::valid
		                                      : FlaxGIDebugStageState::blocked,
		         readiness.flaxResourcesReady ? std::string_view{}
		                                      : std::string_view{"Flax-owned probe resources are unavailable"});
		snapshot.cascadeCount = readiness.flaxCascadeCount;
		snapshot.implementedCascadeCount = readiness.flaxResourcesReady
			? readiness.flaxCascadeCount : 0u;
		snapshot.totalProbes = readiness.flaxResourcesReady
			? readiness.flaxProbesPerCascade.x * readiness.flaxProbesPerCascade.y
			  * readiness.flaxProbesPerCascade.z
			: 0u;
		snapshot.raysPerProbe = getDDGIConfig().raysPerProbe;
		snapshot.surfaceAtlasSampledByTrace = false;

		const bool outputReady = readiness.flaxResourcesReady && readiness.flaxRequested
			&& readiness.flaxOutputReady;
		setStage(FlaxGIDebugStage::lightingSample,
		         outputReady ? FlaxGIDebugStageState::executed : FlaxGIDebugStageState::blocked,
		         outputReady ? std::string_view{}
		                     : std::string_view{"FlaxGI is not enabled or its atlases are unavailable"});
		setStage(FlaxGIDebugStage::finalComposite,
		         outputReady ? FlaxGIDebugStageState::executed : FlaxGIDebugStageState::blocked,
		         outputReady ? std::string_view{}
		                     : std::string_view{"Lighting sample has no valid Flax input"});
		return snapshot;
	}

	FlaxGIDebugViewSet IndirectLighting::getFlaxGIDebugViewSet() const
	{
		return m_radianceCacheFeature.flaxDDGIPass != nullptr ? m_radianceCacheFeature.flaxDDGIPass->getDebugViewSet()
		                                     : FlaxGIDebugViewSet{};
	}

	FlaxGIOutputSelection IndirectLighting::getFlaxDDGIPublishedOutputSelection() const
	{
		return m_radianceCacheFeature.publishedOutput();
	}

	void IndirectLighting::clearDDGIMeshSDF()
	{
		if (m_radianceCacheFeature.globalSDFPass != nullptr)
		{
			m_radianceCacheFeature.globalSDFPass->setMeshSDFList(nullptr, 0u);
		}
		if (!m_radianceCacheFeature.ddgiMeshSDFEntry.sdfTexture.isNull())
		{
			m_peerScene.waitForIdle();
			m_submission.getRHIDevice().destroyTexture(m_radianceCacheFeature.ddgiMeshSDFEntry.sdfTexture);
		}
		if (!m_radianceCacheFeature.ddgiMeshSDFEntry.albedoTexture.isNull())
		{
			m_peerScene.waitForIdle();
			m_submission.getRHIDevice().destroyTexture(m_radianceCacheFeature.ddgiMeshSDFEntry.albedoTexture);
		}
		m_radianceCacheFeature.ddgiMeshSDFEntry = {};
		m_radianceCacheFeature.ddgiMeshSDFLoaded = false;
		m_radianceCacheFeature.ddgiMeshSDFPath.clear();
	}

	bool IndirectLighting::loadDDGIMeshSDF(const std::filesystem::path& path, std::string& outError)
	{
		VKDEMO_CPU_SCOPE("Renderer.LoadMeshSDF");
		outError.clear();
		if (m_radianceCacheFeature.globalSDFPass == nullptr)
		{
			outError = "GlobalSDFPass is not initialized";
			return false;
		}

		SDFLoadResult loadResult{};
		std::vector<rhi::BufferHandle> stagingBuffers;
		m_peerScene.executeUploadCommand([&](rhi::CommandBuffer& cmd)
		{
			loadResult = SDFLoader::load(path, m_submission.getRHIDevice(), cmd, stagingBuffers);
		});
		m_peerScene.waitForIdle();
		for (rhi::BufferHandle staging : stagingBuffers)
		{
			if (!staging.isNull())
			{
				m_submission.getRHIDevice().destroyBuffer(staging);
			}
		}
		if (!loadResult.asset.isValid)
		{
			outError = loadResult.errorMessage.empty()
				           ? ("Failed to load DDGI mesh SDF: " + path.string())
				           : loadResult.errorMessage;
			return false;
		}

		clearDDGIMeshSDF();
		m_radianceCacheFeature.ddgiMeshSDFEntry = GlobalSDFMeshEntry{
			.boundsMin = loadResult.asset.worldBoundsMin,
			.boundsMax = loadResult.asset.worldBoundsMax,
			.resolution = loadResult.asset.resolution,
			.sdfTexture = loadResult.asset.normalizedSDFHandle,
			.albedoTexture = loadResult.asset.albedoHandle,
		};
		m_radianceCacheFeature.ddgiMeshSDFLoaded = true;
		m_radianceCacheFeature.ddgiMeshSDFPath = path.string();
		m_radianceCacheFeature.ddgiConfig.enabled = true;
		resetDDGIHistory();
		if (m_radianceCacheFeature.globalSDFPass->getMeshSDFCount() > 0u)
		{
			const GlobalSDFVolume& globalVolume = m_radianceCacheFeature.globalSDFPass->getVolume();
			const MeshSDFPhysicalResolutionQuality quality = evaluateMeshSDFPhysicalResolution(
				loadResult.asset.worldBoundsMin,
				loadResult.asset.worldBoundsMax,
				loadResult.asset.resolution,
				globalVolume.worldBoundsMin,
				globalVolume.worldBoundsMax,
				globalVolume.resolution);
			if (quality.valid && quality.warningLevel != MeshSDFQualityWarningLevel::none)
			{
				const char* severity = quality.warningLevel == MeshSDFQualityWarningLevel::severe
					? "SEVERE "
					: "";
				LOGW("%sMesh SDF physical resolution warning for %s: thin surfaces and material colors may alias. "
				     "sourceResolution=%ux%ux%u sourceSpacing=(%.3f %.3f %.3f) "
				     "globalVoxel=%.3f ratio=(%.2f %.2f %.2f)",
				     severity,
				     m_radianceCacheFeature.ddgiMeshSDFPath.c_str(),
				     loadResult.asset.resolution.x,
				     loadResult.asset.resolution.y,
				     loadResult.asset.resolution.z,
				     quality.sourceSpacing.x,
				     quality.sourceSpacing.y,
				     quality.sourceSpacing.z,
				     quality.globalVoxelSize,
				     quality.ratio.x,
				     quality.ratio.y,
				     quality.ratio.z);
			}
		}
		LOGI("Loaded DDGI mesh SDF: %s (%ux%ux%u, v%u, albedo=%s)",
		     m_radianceCacheFeature.ddgiMeshSDFPath.c_str(),
		     loadResult.asset.resolution.x,
		     loadResult.asset.resolution.y,
		     loadResult.asset.resolution.z,
		     loadResult.asset.fileVersion,
		     loadResult.asset.hasAlbedoPayload ? "yes" : "white fallback");
		if (!loadResult.asset.hasAlbedoPayload)
		{
			LOGW("DDGI mesh SDF has no albedo payload; probe bounce color will use white fallback. "
			     "Rebake the asset with the current sdf_baker to get material-colored indirect probes.");
		}
		return true;
	}

	void IndirectLighting::rebuildFlaxRadianceSources()
	{
		// Only the SDF path uses the legacy inline array. Hardware traces
		// resolve all local sources through a separate world-space grid.
		const bool hardware = getDDGIConfig().usesHardwareProbes();
		const size_t maxSources = hardware
		    ? m_lightingFeature.pointLights.size() + m_lightingFeature.spotLights.size()
		    : static_cast<size_t>(shaderio::LFlaxDDGIMaxRadianceSources);
		m_radianceCacheFeature.flaxRadianceSources.clear();
		m_radianceCacheFeature.flaxRadianceSources.reserve(maxSources);

		const auto appendLocalLight = [&](const shaderio::LightData& light, uint32_t sourceType)
		{
			if (m_radianceCacheFeature.flaxRadianceSources.size() >= maxSources)
			{
				return;
			}
			shaderio::FlaxDDGIRadianceSource source{};
			source.positionAndRange = glm::vec4(light.positionOrDirection, std::max(light.range, 0.001f));
			source.colorAndType = glm::vec4(light.color * light.intensity, static_cast<float>(sourceType));
			source.directionAndCone = glm::vec4(light.spotDirection, std::cos(light.spotOuterAngle));
			if (hardware && sourceType == shaderio::LFlaxRadianceSourceSpot)
				source.shapeAxisXAndHalfWidth.w = std::cos(light.spotInnerAngle);
			m_radianceCacheFeature.flaxRadianceSources.push_back(source);
		};

		for (const shaderio::LightData& light : m_lightingFeature.pointLights)
		{
			appendLocalLight(light, shaderio::LFlaxRadianceSourcePoint);
		}
		for (const shaderio::LightData& light : m_lightingFeature.spotLights)
		{
			appendLocalLight(light, shaderio::LFlaxRadianceSourceSpot);
		}

		// TLAS hits already carry the live material emission. Mesh bounds
		// approximate emitters only for SDF and retain the upload-time color.
		if (getDDGIConfig().usesHardwareProbes()) return;

		const float sceneRange = m_data.m_sceneView.sceneBoundsValid
			? std::max(glm::length(m_data.m_sceneView.sceneBoundsMax - m_data.m_sceneView.sceneBoundsMin) * 1.25f, 4.0f)
			: 32.0f;
		m_geometryFeature.sceneMeshPool.forEachActive(
			[&](MeshHandle, MeshRecord& mesh)
			{
				if (m_radianceCacheFeature.flaxRadianceSources.size() >= maxSources)
				{
					return;
				}
				const glm::vec3 emissiveFactor = glm::vec3(mesh.emissiveFactor);
				if (std::max({emissiveFactor.x, emissiveFactor.y, emissiveFactor.z}) <= 1.0e-4f)
				{
					return;
				}

				const glm::vec3 localHalfExtent =
					glm::max((mesh.localBoundsMax - mesh.localBoundsMin) * 0.5f, glm::vec3(0.0f));
				const glm::mat3 linearTransform(mesh.transform);
				std::array<uint32_t, 3> axes{0u, 1u, 2u};
				std::sort(axes.begin(), axes.end(), [&](uint32_t lhs, uint32_t rhs)
				{
					return localHalfExtent[lhs] * glm::length(linearTransform[lhs])
					     > localHalfExtent[rhs] * glm::length(linearTransform[rhs]);
				});

				const uint32_t axisXIndex = axes[0];
				const uint32_t axisYIndex = axes[1];
				const uint32_t normalIndex = axes[2];
				const glm::vec3 axisX = safeNormalize(
					linearTransform[axisXIndex], glm::vec3(1.0f, 0.0f, 0.0f));
				const glm::vec3 axisY = safeNormalize(
					linearTransform[axisYIndex], glm::vec3(0.0f, 0.0f, 1.0f));
				glm::vec3 localNormal(0.0f);
				localNormal[normalIndex] = 1.0f;
				const glm::vec3 normal = safeNormalize(
					glm::transpose(glm::inverse(linearTransform)) * localNormal,
					safeNormalize(glm::cross(axisX, axisY), glm::vec3(0.0f, -1.0f, 0.0f)));
				const float halfWidth = std::max(
					localHalfExtent[axisXIndex] * glm::length(linearTransform[axisXIndex]), 0.001f);
				const float halfHeight = std::max(
					localHalfExtent[axisYIndex] * glm::length(linearTransform[axisYIndex]), 0.001f);

				shaderio::FlaxDDGIRadianceSource source{};
				source.positionAndRange = glm::vec4(
					mesh.worldBoundsCenter,
					std::max(sceneRange, mesh.worldBoundsRadius * 8.0f));
				source.colorAndType = glm::vec4(
					emissiveFactor, static_cast<float>(shaderio::LFlaxRadianceSourceEmissive));
				source.directionAndCone = glm::vec4(normal, 0.0f);
				source.shapeAxisXAndHalfWidth = glm::vec4(axisX, halfWidth);
				source.shapeAxisYAndHalfHeight = glm::vec4(axisY, halfHeight);
				m_radianceCacheFeature.flaxRadianceSources.push_back(source);
			});
	}
}
