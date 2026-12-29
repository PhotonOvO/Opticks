#pragma once

#include <glm/glm.hpp>
#include <cstdint>

namespace demo {

// Texture indices refer to decoded images until converted to bindless indices
// on upload. Coefficients are in linear color space and inverse scene units.
struct MaterialLayers {
    glm::vec4 optical{0.f, 0.f, 1.5f, 0.f};  // coat, coat roughness, IOR, thickness
    glm::vec4 sigma{0.f, 0.f, 0.f, 1.f};     // Beer absorption RGB, coat normal scale
    glm::ivec4 maps{-1};                     // transmission R, coat R, coat roughness G, thickness G
    int32_t coatNormal{-1};

    [[nodiscard]] bool active() const noexcept {
        return optical.x > 0 || optical.z != 1.5f || optical.w > 0 || maps.x >= 0;
    }
};

} // namespace demo
