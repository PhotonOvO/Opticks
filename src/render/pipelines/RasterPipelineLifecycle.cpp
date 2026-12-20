#include "RasterPipelineLifecycle.h"
#include "../frame/FrameSubmission.h"
#include "RendererPipelines.h"
#include "../features/Surface/SurfaceFeature.h"
#include "../features/Shadow/ShadowFeature.h"
#include "../features/DebugDraw/DebugDrawFeature.h"
#include "../features/Geometry/GeometryFeature.h"
#include "../../core/ProfilerMarkers.h"

namespace demo
{
	void RasterPipelineLifecycle::destroy() const
	{
		auto& device = m_submission.getRHIDevice();
		m_pipelineResources.destroy(device);
		m_surfaceFeature.pipelines.destroy(device);
		m_shadowFeature.pipelines.destroy(device);
		m_debugDrawFeature.pipelines.destroy(device);
		m_geometryFeature.pipelines.destroy(device);
	}

	void RasterPipelineLifecycle::rebuild() const
	{
		VKDEMO_CPU_SCOPE("Renderer.Device.BuildPipelineResources");
		auto& device = m_submission.getRHIDevice();
		destroy();
		const auto inputs = m_tables.prepareRasterBindings();
		// VK11-ANDROID: standalone sample shaders require physical pointer conversion.
#ifndef MGIP_MINIMAL_RASTER
		if (inputs.backend != rhi::BackendType::d3d12)
		{
			buildSampleRasterPipelines(device, inputs, m_pipelineResources);
		}
#endif
		m_surfaceFeature.build(device, inputs);
		m_shadowFeature.build(device, inputs);
#ifndef MGIP_MINIMAL_RASTER
		m_debugDrawFeature.build(device, inputs);
		if (inputs.backend != rhi::BackendType::d3d12)
		{
			buildSampleComputePipeline(device, m_pipelineResources);
		}
#endif
#ifdef USE_SLANG
		if (const auto table = m_visibility.getGPUCullingArgumentTable(0); !table.isNull())
		{
			m_geometryFeature.buildCulling(device, device.getArgumentTableLayout(table));
		}
		if (const auto table = m_visibility.getShadowCullingArgumentTable(0); !table.isNull())
		{
			m_shadowFeature.buildCulling(device, device.getArgumentTableLayout(table));
		}
#endif
	}
}
