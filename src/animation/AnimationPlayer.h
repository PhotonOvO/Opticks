#pragma once
#include <filesystem>
#include <memory>
#include <span>
#include <glm/glm.hpp>

namespace demo::animation
{
    // Single looping clip and one skinned instance. No backend or Ozz types
    // cross this boundary. The caller owns the frame's output palette.
    class AnimationPlayer
    {
    public:
        explicit AnimationPlayer(const std::filesystem::path& skeletonPath,
                        const std::filesystem::path& clipPath,
                        const std::filesystem::path& skinPath);
        ~AnimationPlayer();
        unsigned meshIndex() const;
        std::span<const float> influences() const;
        float duration() const;
        // World-space ankle/toe midpoint after sample(). w=0 if the rig lacks the pair.
        glm::vec4 footCenter(const glm::mat4& world, bool right) const;
        glm::vec4 sample(float seconds, const glm::mat4& world, std::span<glm::mat4> palette);
    private:
        struct State;
        std::unique_ptr<State> state;
    };
}
