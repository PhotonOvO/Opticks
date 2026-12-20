#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace demo {

// Frame-owned material overrides, indexed in the published scene.
struct MaterialPreview {
  std::uint32_t materialIndex{std::numeric_limits<std::uint32_t>::max()};
  bool baseColorOverridden{false};
  std::array<float, 4> baseColor{1.0f, 1.0f, 1.0f, 1.0f};
  std::optional<float> metallic;
  std::optional<float> roughness;
  std::optional<std::array<float, 3>> emissiveColor;
  std::optional<float> alphaCutoff;
  std::optional<float> normalScale;
  std::optional<float> occlusionStrength;

  [[nodiscard]] bool valid() const noexcept {
    if (materialIndex == std::numeric_limits<std::uint32_t>::max() ||
        !(baseColorOverridden || metallic || roughness || emissiveColor || alphaCutoff ||
          normalScale || occlusionStrength)) return false;
    if (baseColorOverridden)
      for (float component : baseColor)
        if (!std::isfinite(component) || component < 0.0f || component > 1.0f)
          return false;
    const auto validUnit = [](float value) {
      return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
    };
    if (metallic && !validUnit(*metallic)) return false;
    if (roughness && !validUnit(*roughness)) return false;
    if (emissiveColor)
      for (float component : *emissiveColor)
        if (!std::isfinite(component) || component < 0.0f)
          return false;
    if (alphaCutoff && (!std::isfinite(*alphaCutoff) || *alphaCutoff < 0.0f)) return false;
    if (normalScale && !std::isfinite(*normalScale)) return false;
    if (occlusionStrength && !validUnit(*occlusionStrength)) return false;
    return true;
  }
  bool operator==(const MaterialPreview&) const = default;
};

} // namespace demo
