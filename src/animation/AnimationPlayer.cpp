#include "AnimationPlayer.h"
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/skeleton.h>
#include <ozz/animation/runtime/sampling_job.h>
#include <ozz/animation/runtime/local_to_model_job.h>
#include <ozz/base/io/archive.h>
#include <ozz/base/io/stream.h>
#include <ozz/base/containers/vector.h>
#include <ozz/base/maths/soa_transform.h>
#include <ozz/base/maths/simd_math.h>
#include <glm/gtc/type_ptr.hpp>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace demo::animation
{
    struct AnimationPlayer::State
    {
        struct Joint { uint32_t remap; glm::mat4 bind; glm::vec3 low, high; };
        uint32_t mesh{};
        std::vector<Joint> joints;
        std::vector<float> influences;
        ozz::animation::Skeleton skeleton;
        ozz::animation::Animation clip;
        ozz::animation::SamplingJob::Context context;
        ozz::vector<ozz::math::SoaTransform> locals;
        ozz::vector<ozz::math::Float4x4> models;
        int feet[2][2]{{-1, -1}, {-1, -1}};
    };

    template<class T>
    static void loadArchive(const std::filesystem::path& path, T& value)
    {
        ozz::io::File file(path.string().c_str(), "rb");
        if (!file.opened()) throw std::runtime_error("Cannot open " + path.string());
        ozz::io::IArchive archive(&file);
        if (!archive.TestTag<T>()) throw std::runtime_error("Unexpected Ozz archive type");
        archive >> value;
    }

    AnimationPlayer::AnimationPlayer(const std::filesystem::path& skeletonPath,
                        const std::filesystem::path& clipPath,
                        const std::filesystem::path& skinPath)
        : state(std::make_unique<State>())
    {
        auto& s = *state;
        loadArchive(skeletonPath, s.skeleton);
        loadArchive(clipPath, s.clip);
        if (s.skeleton.num_joints() != s.clip.num_tracks() || !(s.clip.duration() > 0.f))
            throw std::runtime_error("Skeleton and clip mismatch");
        s.context.Resize(s.clip.num_tracks());
        s.locals.resize(s.skeleton.num_soa_joints());
        s.models.resize(s.skeleton.num_joints());
        for (int i = 0; i < s.skeleton.num_joints(); ++i)
        {
            std::string_view name(s.skeleton.joint_names()[i]);
            name.remove_prefix(name.rfind(':') + 1);
            if (name == "LeftFoot") s.feet[0][0] = i;
            if (name == "LeftToeBase") s.feet[0][1] = i;
            if (name == "RightFoot") s.feet[1][0] = i;
            if (name == "RightToeBase") s.feet[1][1] = i;
        }
        std::ifstream in(skinPath, std::ios::binary);
        in.exceptions(std::ios::badbit | std::ios::failbit);
        auto read = [&](void* dst, size_t size) { in.read(static_cast<char*>(dst), size); };
        uint32_t header[4];
        read(header, sizeof(header));
        if (header[0] != 0x314e4b53 || !header[2] || header[2] > 1000000 || !header[3] || header[3] > 65)
            throw std::runtime_error("Invalid SKN1 header");
        s.mesh = header[1];
        s.joints.resize(header[3]);
        for (auto& j : s.joints)
        {
            read(&j.remap, 4);
            read(glm::value_ptr(j.bind), 64);
            read(glm::value_ptr(j.low), 12);
            read(glm::value_ptr(j.high), 12);
            if (j.remap >= s.models.size()) throw std::runtime_error("Invalid joint remap");
        }
        s.influences.resize(header[2] * 4);
        read(s.influences.data(), s.influences.size() * sizeof(float));
        for (size_t i = 0; i < s.influences.size(); ++i)
        {
            const float lane = i % 4 == 3 ? -s.influences[i] - 2.f : s.influences[i];
            if (!(lane >= 0 && lane < float(s.joints.size())))
                throw std::runtime_error("Invalid vertex joint index");
        }
    }

    AnimationPlayer::~AnimationPlayer() = default;
    unsigned AnimationPlayer::meshIndex() const { return state->mesh; }
    std::span<const float> AnimationPlayer::influences() const { return state->influences; }
    float AnimationPlayer::duration() const { return state->clip.duration(); }

    glm::vec4 AnimationPlayer::footCenter(const glm::mat4& world, bool right) const
    {
        const auto& joints = state->feet[right ? 1 : 0];
        if (joints[0] < 0 || joints[1] < 0) return glm::vec4(0);
        glm::vec4 ankle, toe;
        ozz::math::StorePtrU(state->models[joints[0]].cols[3], glm::value_ptr(ankle));
        ozz::math::StorePtrU(state->models[joints[1]].cols[3], glm::value_ptr(toe));
        return world * ((ankle + toe) * .5f);
    }

    glm::vec4 AnimationPlayer::sample(float seconds, const glm::mat4& world, std::span<glm::mat4> palette)
    {
        auto& s = *state;
        if (palette.size() < s.joints.size() || !std::isfinite(seconds))
            throw std::runtime_error("Invalid animation sample");
        ozz::animation::SamplingJob sample;
        sample.animation = &s.clip;
        sample.context = &s.context;
        sample.ratio = seconds / duration() - std::floor(seconds / duration());
        sample.output = ozz::make_span(s.locals);
        ozz::animation::LocalToModelJob toModel;
        toModel.skeleton = &s.skeleton;
        toModel.input = ozz::make_span(s.locals);
        toModel.output = ozz::make_span(s.models);
        if (!sample.Run() || !toModel.Run()) throw std::runtime_error("Ozz evaluation failed");
        glm::vec3 low(1e30f), high(-1e30f);
        for (size_t i = 0; i < s.joints.size(); ++i)
        {
            const auto& j = s.joints[i];
            glm::mat4 pose;
            for (int c = 0; c < 4; ++c)
                ozz::math::StorePtrU(s.models[j.remap].cols[c], glm::value_ptr(pose[c]));
            palette[i] = pose * j.bind;
            const auto matrix = world * palette[i];
            const auto center = glm::vec3(matrix * glm::vec4((j.low + j.high) * .5f, 1));
            const auto half = (j.high - j.low) * .5f;
            const auto extent = glm::abs(glm::vec3(matrix[0])) * half.x
                              + glm::abs(glm::vec3(matrix[1])) * half.y
                              + glm::abs(glm::vec3(matrix[2])) * half.z;
            low = glm::min(low, center - extent);
            high = glm::max(high, center + extent);
        }
        return glm::vec4((low + high) * .5f, glm::length(high - low) * .5f + .01f);
    }
}
