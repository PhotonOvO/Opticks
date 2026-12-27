#pragma once

#include <string_view>
#include <vector>
#include <glm/vec4.hpp>

namespace demo::grass {
inline constexpr std::string_view tuftMaterial = "Opticks_Grass_Tuft";

// XYZ is the world-space seed position, W is the local canopy height.
struct Patch {
    glm::vec4 sphere{};
    std::vector<glm::vec4> seeds;
};
using Field = std::vector<Patch>;
} // namespace demo::grass
