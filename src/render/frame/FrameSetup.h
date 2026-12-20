#pragma once

#include "../renderer/IRenderer.h"
#include "../../core/logger.h"
#include <string_view>
#include "../features/Presentation/SessionUi.h"
#include "../gpu_scene/SceneAccess.h"
#include "../diagnostics/DebugAccess.h"
#include "../diagnostics/TelemetryAccess.h"
#include "../diagnostics/SceneValidationAccess.h"
#include "../features/Presentation/DisplayServices.h"
#include "../renderer/RendererDebugServices.h"
#include "../../rhi/RHIFactory.h"

#include <stdexcept>

namespace demo
{
	inline std::unique_ptr<rhi::Device> checkedDevice(std::unique_ptr<rhi::Device> device, rhi::BackendType expected)
	{
		if (device && device->getBackendInfo().type != expected)
			throw std::invalid_argument("Injected device does not match renderer backend");
		return device;
	}

	// A device owns uploads and scene data. No product feature lives here.
	struct SceneDevice final
	{
		DeviceSession& m_session;
		RasterFrameResources m_frames;
		RasterDeviceState m_deviceState;
		SceneTransfers m_assets{m_session.gpu, m_deviceState};
		SceneTargetAccess m_sceneTargets{m_session.gpu, m_session.display, m_deviceState, m_assets};
		LightUniforms m_uniforms{m_frames, m_session.gpu, m_deviceState, m_assets, m_sceneTargets};
		CullingStreams m_streams{m_frames, m_session.gpu, m_deviceState, m_assets, m_sceneTargets};
		RasterTables m_tables{m_frames, m_session.gpu, m_deviceState, m_assets, m_uniforms, m_sceneTargets, m_streams};
		FrameSubmission m_submission{m_deviceState, m_frames, m_session.gpu, m_session.display,
		                             m_assets, m_uniforms, m_sceneTargets, m_streams, m_tables};
		GPUScene m_scene;

		SceneDevice(DeviceSession& device, rhi::BackendType backend, std::unique_ptr<rhi::Device> source = {})
			: m_session(device), m_deviceState(m_session.gpu, backend)
		{
			if (source) m_session.gpu.adoptDevice(checkedDevice(std::move(source), backend));
			m_assets.initializeAssets(m_frames);
		}
		~SceneDevice()
		{
			m_assets.clearResourceBinding();
			m_sceneTargets.m_swapchainDependent.sceneTargets = {};
		}
		SceneDevice(const SceneDevice&) = delete;
		SceneDevice& operator=(const SceneDevice&) = delete;
	};

	inline void connectScreenFeatures(ScreenFeatures selection, ScreenSpaceFeature& screen, PostProcessFeature& post)
	{
		FeatureLinks links;
		links.publish(Signal::depth, "Depth");
		links.publish(Signal::normal, "GBuffer");
		links.publish(Signal::camera, "View");
		links.publish(Signal::history, "TemporalHistory");
		links.connectScreen(selection);
		screen.targets.selected = {links.available(Signal::occlusion),
		                                        links.available(Signal::reflection), selection.bloom, selection.history};
		post.bloomEnabled = selection.bloom;
	}

	// Wire operations to borrowed product features. Plans retire before their owners.
	struct FrameSetup final
	{
		const GraphRecipe program;
		RayResources* m_rays{};
		TemporalBindings m_temporal;
		FrameState m_data;
		PassGenerations m_plans;
		VisibilitySetup m_visibilityOps;
		SceneUpdates m_sceneOps;
		LightingSetup m_lightingOps;
		OverlayInteraction m_uiOps;
		IndirectLighting m_giOps;
		FramePreparation m_frameOps;
		PipelineLifecycle m_lifeOps;

		template<class Pipeline>
		FrameSetup(SceneDevice& device, Pipeline& pipeline)
			: program(pipeline.recipe()),
			  m_temporal{pipeline.m_reconstructionFeature, pipeline.m_postProcessFeature, pipeline.m_lightingFeature, device.m_submission, device.m_sceneTargets},
			  m_data{pipeline.m_screenSpaceFeature, pipeline.m_shadowFeature, pipeline.m_policy, pipeline.m_reconstructionFeature},
			  m_visibilityOps{
				  pipeline.m_geometryFeature, pipeline.m_shadowFeature, pipeline.m_debugDrawFeature, pipeline.m_sort, device.m_submission,
				  device.m_deviceState, device.m_streams, device.m_scene, m_data},
			  m_sceneOps{
				  pipeline.m_geometryFeature, pipeline.m_surfaceFeature, pipeline.m_shadowFeature, pipeline.m_lightingFeature, m_rays,
				  pipeline.m_reconstructionFeature, pipeline.m_postProcessFeature, pipeline.m_sort, device.m_submission, device.m_deviceState,
				  device.m_sceneTargets, device.m_streams, device.m_assets, m_temporal, device.m_scene,
				  m_data, m_visibilityOps},
			  m_lightingOps{
				  pipeline.m_surfaceFeature, pipeline.m_shadowFeature, pipeline.m_lightingFeature, pipeline.m_screenSpaceFeature, pipeline.m_policy,
				  pipeline.m_radianceCacheFeature, m_rays, pipeline.m_reconstructionFeature, pipeline.m_postProcessFeature, device.m_submission,
				  device.m_deviceState, device.m_sceneTargets, device.m_uniforms, device.m_tables, m_temporal,
				  m_data, m_sceneOps, m_visibilityOps},
			  m_uiOps{
				  device.m_assets, m_data, m_sceneOps},
			  m_giOps{
				  pipeline.m_geometryFeature, pipeline.m_lightingFeature, pipeline.m_policy, pipeline.m_radianceCacheFeature, m_rays,
				  pipeline.m_reconstructionFeature, pipeline.m_debugDrawFeature, pipeline.m_furnace, device.m_submission, device.m_sceneTargets,
				  device.m_assets, device.m_scene, program.type, m_data, m_sceneOps,
				  m_lightingOps, m_uiOps},
			  m_frameOps{
				  pipeline.m_geometryFeature, pipeline.m_surfaceFeature, pipeline.m_shadowFeature, pipeline.m_lightingFeature, pipeline.m_screenSpaceFeature,
				  pipeline.m_policy, pipeline.m_reconstructionFeature, pipeline.m_postProcessFeature, pipeline.m_sort,
				  device.m_submission, device.m_deviceState, device.m_sceneTargets, device.m_streams, device.m_uniforms,
				  device.m_tables, device.m_assets, m_temporal, device.m_scene, m_plans,
				  m_data, m_sceneOps, m_lightingOps, m_giOps, m_uiOps,
				  m_visibilityOps},
			  m_lifeOps{
				  pipeline.m_pipelineResources, pipeline.m_geometryFeature, pipeline.m_surfaceFeature, pipeline.m_shadowFeature, pipeline.m_lightingFeature,
				  pipeline.m_screenSpaceFeature, pipeline.m_policy, pipeline.m_radianceCacheFeature, m_rays, pipeline.m_reconstructionFeature,
				  pipeline.m_postProcessFeature, pipeline.m_debugDrawFeature, pipeline.m_sort, pipeline.m_furnace, device.m_submission,
				  device.m_deviceState, device.m_sceneTargets, device.m_streams, device.m_tables, m_temporal,
				  device.m_scene, program, m_plans, m_data, m_sceneOps,
				  m_lightingOps, m_giOps, m_uiOps, m_visibilityOps, m_frameOps}
		{
			m_sceneOps.installResourceBindings();
		}
		~FrameSetup() { m_lightingOps.shutdownCSMShadowResources(); }
		FrameSetup(const FrameSetup&) = delete;
		FrameSetup& operator=(const FrameSetup&) = delete;
	};
}
