#pragma once
#ifdef MGIP_TILE_DEFERRED
#include "../features/TileDeferred/TileDeferredFeature.h"
#endif
#include "../frame/FrameSetup.h"

namespace demo
{
	struct MobilePipeline final
	{
		explicit MobilePipeline(ScreenFeatures features)
		{
#if defined(MGIP_COMPACT_RASTER)
            m_radianceCacheFeature.ddgiConfig.enabled = false;
#endif
			connectScreenFeatures(features, m_screenSpaceFeature, m_postProcessFeature);
		}

		PipelineResources m_pipelineResources;
		GeometryFeature m_geometryFeature;
		SurfaceFeature m_surfaceFeature;
		ShadowFeature m_shadowFeature;
		LightingFeature m_lightingFeature;
		ScreenSpaceFeature m_screenSpaceFeature;
		FramePolicy m_policy;
		RadianceCacheFeature m_radianceCacheFeature;
		ReconstructionFeature m_reconstructionFeature;
		PostProcessFeature m_postProcessFeature;
		DebugDrawFeature m_debugDrawFeature;
		VisibilitySortFeature m_sort;
		FurnaceResources m_furnace;


#ifdef MGIP_TILE_DEFERRED
        TileDeferredFeature tile;
#endif
        static constexpr auto type = RendererType::mobile;
		GraphRecipe recipe()
		{
			return {type, [this](PassExecutor& graph, RenderPath path) { compose(graph, path); }};
		}

		void compose(PassExecutor& graph, RenderPath path)
		{
			if (path != RenderPath::raster) throw std::invalid_argument("Mobile requires raster");
#if !defined(MGIP_NO_HIZ)
            m_surfaceFeature.scheduleDepth(graph);
#endif
			m_geometryFeature.scheduleCulling(graph);
			m_sort.schedule(graph);
			m_lightingFeature.scheduleClusters(graph);
			m_radianceCacheFeature.scheduleProbes(graph);
			m_shadowFeature.schedule(graph);
#ifdef MGIP_TILE_DEFERRED
            tile.schedule(graph, m_surfaceFeature.localSurface(), m_lightingFeature.localRead());
            // Resolve occlusion from final depth. Local GBuffer values have expired.
            m_screenSpaceFeature.scheduleGtao(graph);
            // Background is evaluated by the local lighting phase.
#else
            m_surfaceFeature.scheduleGBuffer(graph);
			m_screenSpaceFeature.scheduleGtao(graph);
			m_screenSpaceFeature.scheduleSsr(graph);
			m_surfaceFeature.scheduleVelocity(graph);
			m_lightingFeature.scheduleLighting(graph);
#endif
			m_surfaceFeature.scheduleForward(graph);
#ifndef MGIP_MINIMAL_RASTER
			m_debugDrawFeature.schedule(graph);
#endif
			m_reconstructionFeature.scheduleTemporal(graph);
			m_postProcessFeature.scheduleBloom(graph);
			m_postProcessFeature.scheduleComposite(graph);
		}
	};
}
