#pragma once
#include "../render/renderer/RendererSettings.h"
#include "../render/renderer/FeatureSelection.h"
#include "../render/renderer/RenderTypes.h"
#include <array>
#include <string>
#include <string_view>
#include <span>

namespace demo::host {
enum class Parameter {
  pipeline, scale, frustum, occlusion, clustered, atlas, shadow, pointLights, power,
  gtao, radius, intensity, ssr, thickness, taa, bloom, bloomPower, exposure,
  saturation, contrast, tonemap, rtgi, reflections, rtao, direct, debugView, stats, frontierMode, samples, bounces, seed, block, aov, sky, skyYaw, restir, compact, raySamples, rayBounces, rayDistance, rayBias, rayView, previewSun, probeGI, probeCascade, probeBrightness, probeMultiBounce, tvb2, cyclesLights, rayFrames, objectMotion, worldCache, adaptiveRays, rayBudget, rayUpscale, resolutionBudget, lightTree, pathReuse, guiding, wavefront, materialBins, lodPixels, proxyPixels, textureBudget, frameBudget, texturePages, raySeed, queueCapacity, rayDenoise, cacheSlots, reuseTime, reuseSpace, reuseValidate, shiftMapping, lodTransition, vtStream, vtStorage, blasBudget, geometryBudget, residentBudget, frontierAov, rasterFrames, softSun, count
};
enum class Kind { toggle, scalar, choice };

struct FeatureParameter {
  Parameter id;
  const char* key;
  const char* label;
  const char* group;
  Kind kind;
  float initial, low, high;
  const char* pipeline = "";
  const char* parent = "";
  std::span<const char* const> choices{};
};
std::span<const FeatureParameter> catalog();
const std::string& schema();
struct RenderSettings {
  std::array<float, size_t(Parameter::count)> values{};
  RenderSettings();
  void applyBistroQuality();
  void set(const FeatureParameter&, float);
  void set(std::string_view key, std::string_view value);
  float operator[](Parameter key) const { return values.at(size_t(key)); }
  RendererType type() const;
  bool hybrid() const { return type()==RendererType::frontier && (*this)[Parameter::frontierMode]==2; }
  bool reference() const { return type()==RendererType::frontier && (*this)[Parameter::frontierMode]==1; }
  ScreenFeatures screen() const;
  ScreenFeatures residentScreen() const;
  const char* modeName() const;
  bool samePipeline(const RenderSettings& other) const;
  RendererSettings apply(RenderParams& params) const;
  void validate() const;
};
}
