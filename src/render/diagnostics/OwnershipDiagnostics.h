#pragma once
#include "RendererDiagnostics.h"
#include <cstddef>

namespace demo
{
	struct OwnershipInputs final
	{
		uint32_t currentCount{};
		uint32_t safeCount{};
		size_t passCount{};
		bool hasSceneAttachments{};
		bool hasLightingResources{};
		bool hasShadowResources{};
		bool hasMaterialDescriptors{};
		bool persistent{};
		bool depthPyramid{};
		bool depthPass{};
		bool sortPass{};
		bool skybox{};
		bool velocity{};
		bool taa{};
		bool prefilter{};
		bool downsample{};
		bool finalColor{};
	};

	void updateResourceOwnership(RendererRuntimeStats& stats, const OwnershipInputs& input);
}
