#pragma once
#include "../frame/FrameSetup.h"
#ifdef HMOBILE_APPLE_TILE
#include "../features/TileDeferred/TileDeferredFeature.h"
#endif

namespace demo
{
	struct HMobilePipeline final
	{
		explicit HMobilePipeline(ScreenFeatures features)
		{
			// All scrolling grids share one update budget, including on camera cuts.
			auto& gi = m_radianceCacheFeature.ddgiConfig;
			gi.enabled = false;
			gi.enableGlobalSurfaceAtlas = false;
			gi.giDistance = 6.f;
			gi.maxCascades = 4;
			gi.probeSpacing = 1.5f;
			gi.indirectLightingIntensity = 1.0f;
			gi.maxUpdatedProbesPerFrame = 168;
			gi.raysPerProbe = 64;
			gi.probeHistoryWeight = 0.75f;
			gi.probeClassificationFrequency = 1;
#ifdef HMOBILE_APPLE_TILE
			features.gtao = features.ssr = false;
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

		std::unique_ptr<RayResources> rays;
		RayResources* select(bool rayQueries)
		{
			if (!rayQueries) rays.reset();
			else if (!rays) rays = std::make_unique<RayResources>();
			auto& gi = m_radianceCacheFeature.ddgiConfig;
			gi.enabled = gi.flaxGIHardwareRayTracing = rayQueries;
			return rays.get();
		}

		static constexpr auto type = RendererType::hmobile;
		GraphRecipe recipe()
		{
			return {type, [this](PassExecutor& graph, RenderPath path) { compose(graph, path); },
			        [this](bool available) { return select(available); }, nullptr, RenderPath::hybridRT,
                    [](RendererSupport& support, bool raysAvailable) {
                        if (!raysAvailable) support.diagnostic = "HMobile raster fallback: no usable ray-query kernel path";
                    }};
		}

		void compose(PassExecutor& graph, RenderPath path)
		{
			if (path == RenderPath::raster) return raster(graph);
			if (!rays) throw std::logic_error("Ray modules unavailable");
			if (path != RenderPath::hybridRT) throw std::invalid_argument("Unsupported render path");
			hybridRT(graph);
		}

	private:
#ifdef HMOBILE_APPLE_TILE
		TileDeferredFeature tile;
#ifdef HMOBILE_CINEMATIC
        struct ReflectionPass final : ComputePassNode
        {
            const FlaxDDGIPass* probes{};
            const char* getName() const override { return "BistroRTReflection"; }
            bool staticDependencies() const noexcept override { return true; }
            HandleSlice<PassResourceDependency> getDependencies() const override
            {
                using namespace rhi;
                static const std::array deps{
                    PassResourceDependency::texture(kPassSceneDepthHandle,demo::ResourceAccess::read,
                        StageFlags::compute,HazardFlags::textureWrites,ResourceState::ShaderRead).required(),
                    PassResourceDependency::texture(kPassGBuffer0Handle,demo::ResourceAccess::read,
                        StageFlags::compute,HazardFlags::textureWrites,ResourceState::ShaderRead).required(),
                    PassResourceDependency::texture(kPassGBuffer1Handle,demo::ResourceAccess::read,
                        StageFlags::compute,HazardFlags::textureWrites,ResourceState::ShaderRead).required(),
                    PassResourceDependency::texture(kPassSceneColorHdrHandle,demo::ResourceAccess::readWrite,
                        StageFlags::compute,HazardFlags::textureWrites,ResourceState::General).required()
                };
                return {deps.data(),uint32_t(deps.size())};
            }
            void execute(const PassContext& c) const override { probes->reflectScene(c); }
        } reflections;
#endif
		void tiled(PassExecutor& graph)
		{
			tile.schedule(graph, m_surfaceFeature.localSurface(), m_lightingFeature.localRead());
			m_surfaceFeature.scheduleVelocity(graph);
			m_surfaceFeature.scheduleForward(graph);
#ifdef HMOBILE_CINEMATIC
            reflections.probes=m_radianceCacheFeature.flaxDDGIPass.get();
            if (reflections.probes) graph.addPass(reflections);
#endif
			m_reconstructionFeature.scheduleTemporal(graph);
			m_postProcessFeature.scheduleBloom(graph);
			m_postProcessFeature.scheduleComposite(graph);
		}
#endif
		void raster(PassExecutor& graph)
		{
			m_surfaceFeature.scheduleDepth(graph);
			m_geometryFeature.scheduleCulling(graph);
			m_sort.schedule(graph);
			m_lightingFeature.scheduleClusters(graph);
			m_radianceCacheFeature.scheduleProbes(graph);
			m_shadowFeature.schedule(graph);
#ifdef HMOBILE_APPLE_TILE
			return tiled(graph);
#endif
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
			m_lightingFeature.scheduleClusters(graph);
			m_radianceCacheFeature.scheduleProbes(graph);
			m_shadowFeature.schedule(graph);
#ifdef HMOBILE_APPLE_TILE
			return tiled(graph);
#endif
			m_surfaceFeature.scheduleGBuffer(graph);
			m_screenSpaceFeature.scheduleGtao(graph);
			m_screenSpaceFeature.scheduleSsr(graph);
			m_surfaceFeature.scheduleVelocity(graph);
			rays->passes.scheduleDirect(graph);
			m_radianceCacheFeature.scheduleCache(graph);
			rays->passes.scheduleTrace(graph);
			m_reconstructionFeature.scheduleDenoise(graph);
			m_lightingFeature.scheduleLighting(graph);
			m_surfaceFeature.scheduleForward(graph);
			m_surfaceFeature.scheduleHistoryCapture(graph);
			m_debugDrawFeature.schedule(graph);
			m_reconstructionFeature.scheduleTemporal(graph);
			m_postProcessFeature.scheduleBloom(graph);
			m_debugDrawFeature.scheduleQuad(graph);
			m_postProcessFeature.scheduleComposite(graph);
		}
	};
}
