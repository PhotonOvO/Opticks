#pragma once
#include "../features/PathTracing/PathTracingFeature.h"
#include "../frame/FrameSetup.h"
#include "../features/FrontierHybridRT/FrontierHybridFeature.h"
#include <cstdlib>

namespace demo
{
	struct FrontierPipeline final
	{
		explicit FrontierPipeline(ScreenFeatures features)
		{
			connectScreenFeatures(features, m_screenSpaceFeature, m_postProcessFeature);
            if (const char* folder = std::getenv("MGIP_FRONTIER_LIGHTING"))
                m_lightingFeature.bakedLightingPath = folder;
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

        // RT geometry, material tables and AS live across graph changes.
        struct FrontierScene {
            std::unique_ptr<RayResources> rays;
            RayResources* select(bool supported) {
                if (!supported) rays.reset();
                else if (!rays) rays = std::make_unique<RayResources>();
                return rays.get();
            }
        } scene;
        FrontierHybridFeature hybrid;
        IndirectLighting* lighting{};
        RenderPath requestedPath() const {
            const bool reference = m_policy.introSchedule.mode == IntroMode::Reference;
            if (reference && hybrid.settings.enabled)
                throw std::logic_error("Conflicting Frontier render paths");
            return reference ? RenderPath::pathTracing :
                   hybrid.settings.enabled ? RenderPath::hybridRT : RenderPath::raster;
        }
		PathTracingFeature reference;
		static constexpr auto type = RendererType::frontier;
		GraphRecipe recipe()
		{
			return {type, [this](PassExecutor& graph, RenderPath path) { compose(graph, path); },
			        [this](bool available) { return scene.select(available); }, &reference.referencePass.recordReference,
                    RenderPath::raster, [](RendererSupport& info, bool ready) {
                        info.frontierHybrid = ready && info.apiRayQuery && FrontierHybridFeature::available();
                        if (!ready) info.diagnostic = "Frontier raster only: no usable ray-query kernel path";
                    }};
		}

		void compose(PassExecutor& graph, RenderPath path)
		{
			if (path == RenderPath::raster) return raster(graph);
			if (!scene.rays) throw std::logic_error("Ray modules unavailable");
			if (path == RenderPath::pathTracing) return pathTracing(graph);
			if (path != RenderPath::hybridRT) throw std::invalid_argument("Unsupported render path");
			hybridRT(graph);
		}

	private:
		void raster(PassExecutor& graph)
		{
			m_surfaceFeature.scheduleDepth(graph);
			m_geometryFeature.scheduleCulling(graph);
			m_sort.schedule(graph);
			m_lightingFeature.scheduleClusters(graph);
			m_radianceCacheFeature.scheduleProbes(graph);
			m_shadowFeature.schedule(graph);
			m_surfaceFeature.scheduleGBuffer(graph);
			m_screenSpaceFeature.scheduleGtao(graph);
			m_screenSpaceFeature.scheduleSsr(graph);
			m_surfaceFeature.scheduleVelocity(graph);
			m_lightingFeature.scheduleLighting(graph);
			m_surfaceFeature.scheduleForward(graph);
			m_debugDrawFeature.schedule(graph);
			m_reconstructionFeature.scheduleTemporal(graph);
			m_postProcessFeature.scheduleBloom(graph);
			m_postProcessFeature.scheduleComposite(graph);
		}

		void hybridRT(PassExecutor& graph)
		{
			m_surfaceFeature.scheduleDepth(graph);
			m_geometryFeature.scheduleCulling(graph);
			m_sort.schedule(graph);
            m_surfaceFeature.scheduleGBuffer(graph);
            m_surfaceFeature.scheduleVelocity(graph);
            if (!lighting) throw std::logic_error("Frontier lighting inputs not attached");
            hybrid.schedule(graph, *lighting);
            m_postProcessFeature.scheduleBloom(graph);
            m_postProcessFeature.scheduleComposite(graph);
        }

		void pathTracing(PassExecutor& graph)
		{
			if (m_policy.referenceDebugGuides)
			{
				m_surfaceFeature.scheduleDepth(graph);
				m_geometryFeature.scheduleCulling(graph);
				m_sort.schedule(graph);
				m_surfaceFeature.scheduleGBuffer(graph);
				m_surfaceFeature.scheduleVelocity(graph);
			}
			reference.schedule(graph);
			if (m_policy.referenceDebugGuides) m_debugDrawFeature.scheduleQuad(graph);
			m_postProcessFeature.scheduleComposite(graph);
		}
	};
}
