#include "../../src/app/BistroDusk.h"
#include <cmath>

int main()
{
    demo::GltfModel scene;
    scene.materials.resize(3);
    auto& dry = scene.materials[0];
    dry.name = "Cobblestone_Small";
    dry.materialWorkflow = 1;
    dry.roughnessFactor = .2f;
    auto& wet = scene.materials[1];
    wet = dry;
    wet.name = "Cobblestone_Wet";
    auto& mr = scene.materials[2];
    mr.name = dry.name;
    mr.roughnessFactor = .8f;
    scene.lights.resize(2);
    scene.lights[0].type = demo::SceneLightType::directional;
    scene.lights[1].range = .5f;
    demo::bistro::relight(scene);
    if (!(dry.roughnessFactor < wet.roughnessFactor && dry.roughnessFactor > .2f)) return 1;
    if (mr.roughnessFactor != .8f || mr.normalScale != 1.f || wet.baseColorFactor.a != 1.f) return 2;
    if (scene.lights[0].intensity != 1.f || scene.lights[1].range != .5f ||
        scene.lights[1].intensity >= 1.f || scene.lights[1].intensity <= 0.f) return 3;
    demo::DirectionalLightSettings light;
    demo::bistro::sun(light);
    if (std::abs(glm::length(light.direction)-1.f) > 1.e-5f || light.direction.y >= 0.f) return 4;
    demo::DebugPassOptions options;
    options.renderScale = .83f;
    demo::bistro::grade(options);
    if (options.renderScale != .83f || options.tonemapMode != 1) return 5;
    return 0;
}
