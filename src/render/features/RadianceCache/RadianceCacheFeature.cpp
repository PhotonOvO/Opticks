#include "RadianceCacheFeature.h"
#include <algorithm>

namespace demo
{
	uint32_t RadianceCacheFeature::initializeProbes(rhi::Device& device, const DDGIConfig& config)
	{
		const uint32_t cascadeCount =
			std::min(config.maxCascades, FlaxDDGIResources::kMaxCascades);
		std::vector<glm::uvec3> probesPerCascade(cascadeCount);
		for (uint32_t c = 0; c < cascadeCount; ++c) {
			probesPerCascade[c] = FlaxDDGIResources::computeProbesPerCascade(config, c, cascadeCount);
		}

		flaxDDGIResources.init(device, config, probesPerCascade);

		if (config.enableGlobalSurfaceAtlas)
		{
			surfaceAtlasResources.init(device, config);
		}
		return cascadeCount;
	}

	void RadianceCacheFeature::shutdownProbes()
	{
		if (flaxDDGIPass != nullptr)
		{
			flaxDDGIPass->shutdownResources();
		}
		flaxDDGIResources.deinit();
		surfaceAtlasResources.deinit();
		flaxDDGICascades.clear();
		flaxCascadeFrameCounters.clear();
		flaxCascadesNeedUpdate = true;
	}
}
