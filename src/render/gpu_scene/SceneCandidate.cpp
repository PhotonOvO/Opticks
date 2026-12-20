#include "SceneCandidate.h"
#include <cmath>
#include <stdexcept>
#include <utility>

namespace demo {
RuntimeSceneCandidate prepareRuntimeScene(SceneAsset asset, RuntimeSceneUpdate update)
{
  applyRuntimeSceneInputs(asset, update);
  auto view = makeSceneAssetView(asset);
  auto plan = SceneUploadPlanner{}.build(view).plan;
  auto result = SceneUploadPlanner::validate(view, plan);
  if(!result.valid)
    throw std::invalid_argument(result.error);
  for(size_t i = 0; i < asset.nodes.size(); ++i)
  {
    const auto& world = plan.transforms.worldTransforms.at(i);
    for(int column = 0; column < 4; ++column)
      for (int row = 0; row < 4; ++row)
        if (!std::isfinite(world[column][row]))
          throw std::invalid_argument("Non-finite scene transform");
    asset.nodes[i].worldTransform = world;
  }
  return {std::move(asset), std::move(plan)};
}
} // namespace demo
