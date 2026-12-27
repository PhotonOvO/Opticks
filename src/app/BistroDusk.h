#pragma once

#include "../loader/GltfLoader.h"
#include "../render/renderer/RenderTypes.h"
#include <algorithm>
#include <string_view>

namespace demo::bistro {
// Art direction is opt-in and restricted to the staged Bistro ML scene.
// The source glTF, desktop defaults and other mobile scenes are unchanged.
inline void grade(DebugPassOptions& options)
{
    options.tonemapMode = 1; // AgX
    options.exposureTargetLuminance = .205f;
    options.iblIntensity = .73f;
    options.colorSaturation = 1.23f;
    options.colorContrast = 1.055f;
    options.vignetteIntensity = .041f;
    options.bloomIntensity = .066f;
    options.bloomThreshold = 1.45f;
}

inline void relight(GltfModel& model)
{
    const glm::vec3 tungsten(1.f, .64f, .34f);
    for (auto& light : model.lights)
    {
        if (light.type == SceneLightType::directional) continue;
        // Small colored festoon bulbs stay distinguishable. Keep their range
        // and all authored cone angles, and balance the fixtures against dusk.
        const bool festoon = light.type == SceneLightType::point && light.range < .6f;
        light.color = glm::mix(light.color, tungsten, festoon ? .32f : .54f);
        light.intensity *= festoon ? .32f : .46f;
    }
    for (auto& mat : model.materials)
    {
        const std::string_view name(mat.name);
        auto has = [name](std::string_view part) { return name.find(part) != name.npos; };
        if (has("StringLights"))
        {
            const auto e = mat.emissiveFactor;
            mat.emissiveFactor = .48f * glm::mix(e, tungsten * std::max({e.x,e.y,e.z}), .32f);
        }
        else if (has("bulb") || has("Bulb") || has("emissive") || has("Lantern"))
            mat.emissiveFactor *= .42f * tungsten;
        // SG stores gloss (one minus roughness) in roughnessFactor. Keep
        // authored texture variation and the distinction between dry/wet stone.
        if (mat.materialWorkflow != 0 && (has("Cobble") || has("Curbstones")))
        {
            const bool wet = has("Wet");
            mat.roughnessFactor = wet ? .72f : std::clamp(mat.roughnessFactor, .39f, .61f);
            mat.normalScale *= .87f;
            mat.baseColorFactor *= glm::vec4(.94f, .91f, .86f, 1.f);
        }
    }
}

inline void sun(DirectionalLightSettings& key)
{
    // Same direction as the offline visibility rays in bake_bistro_dusk.py.
    key.direction = -glm::normalize(glm::vec3(-.29f, .72f, .63f));
    key.color *= glm::vec3(1.72f, 1.10f, .59f);
}
} // namespace demo::bistro
