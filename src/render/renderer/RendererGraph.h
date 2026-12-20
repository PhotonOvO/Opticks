#pragma once

#include "../pipelines/IntroSupport.h"
#include "../features/Geometry/GeometryFeature.h"
#include "../features/Surface/SurfaceFeature.h"
#include "../features/Shadow/ShadowFeature.h"
#include "../features/Lighting/LightingFeature.h"
#include "../features/ScreenSpace/ScreenSpaceFeature.h"
#include "../features/HybridRT/HybridRTFeature.h"
#include "../features/RadianceCache/RadianceCacheFeature.h"
#include "../features/Reconstruction/ReconstructionFeature.h"
#include "../features/PostProcess/PostProcessFeature.h"
#include "../features/DebugDraw/DebugDrawFeature.h"

#include <functional>

namespace demo
{
	struct RayResources;
	using ReferenceRecorder = std::function<void(const PassContext&)>;

	// Product callbacks capture the owning pipeline. FrameSetup is destroyed first.
	struct GraphRecipe
	{
		RendererType type;
		std::function<void(PassExecutor&, RenderPath)> compose;
		std::function<RayResources*(bool)> select = [](bool) -> RayResources* { return nullptr; };
		ReferenceRecorder* referenceRecorder{};
        RenderPath initialRayPath{RenderPath::raster};
        void (*describe)(RendererSupport&, bool){};
	};
}
