#pragma once
#include "../../scene/RuntimeSceneUpdate.h"
#include "SceneUploadPlanner.h"

namespace demo {
struct RuntimeSceneCandidate {
  SceneAsset asset;
  SceneUploadPlan plan;
};

// Prepare a private candidate for upload. The published scene is untouched on
// failure. Pass an rvalue on initial load to avoid copying projection metadata.
[[nodiscard]] RuntimeSceneCandidate prepareRuntimeScene(SceneAsset asset, RuntimeSceneUpdate update = {});

} // namespace demo
