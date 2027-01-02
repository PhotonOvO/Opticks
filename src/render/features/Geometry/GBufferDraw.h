#pragma once

#include "../../resources/ShaderInterop.h"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace shaderio
{
#include "../../../../shaders/gbuffer_draw.h"
}

namespace demo
{
    static_assert(sizeof(shaderio::GBufferDraw) == 192);
    static_assert(offsetof(shaderio::GBufferDraw, materialSlots) == 96);
    static_assert(offsetof(shaderio::GBufferDraw, emissiveTextureIndex) == 124);
    static_assert(offsetof(shaderio::GBufferDraw, prevModelMatrix) == 128);
    static_assert(shaderio::LMaterialTextureCapacity <= 512 && shaderio::LGrassBedWorkflow < 4u);

    template<bool InlineFactors = false>
    [[nodiscard]] inline shaderio::GBufferDraw packGBufferDraw(
        const shaderio::DrawUniforms& draw, uint32_t drawIndex)
    {
        // The shader sign-extends each 10-bit texture index, including -1.
        const auto slot = [](int32_t value) { return uint32_t(value) & 0x3ffu; };
        const uint32_t slots = slot(draw.baseColorTextureIndex)
            | (slot(draw.normalTextureIndex) << 10)
            | (slot(draw.metallicRoughnessTextureIndex) << 20)
            | (uint32_t(draw.materialWorkflow) << 30);
        const glm::vec3 emission(draw.emissiveFactor);
        const bool extra = draw.occlusionTextureIndex >= 0 || emission != glm::vec3(0.0f);
        uint32_t payload = extra ? drawIndex + 1u : 0u;
        if constexpr (InlineFactors)
        {
            // A Vulkan storage descriptor's maxStorageBufferRange fits in uint32_t.
            // Even the largest 192-byte record array leaves both high index bits free.
            static_assert(UINT32_MAX / sizeof(shaderio::GBufferDraw) < (1u << 30));
            const auto bits = std::bit_cast<uint32_t>(draw.roughnessFactor);
            const bool direct = !extra && draw.normalScale == 1.f && draw.baseColorFactor.a == 1.f &&
                                draw.alphaCutoff == 0.5f && !(bits & 0x80000000u);
            const uint32_t reference = (extra ? 0xc0000000u : 0x80000000u) | drawIndex;
            payload = direct ? bits : reference;
        }
        return {
            draw.modelMatrix, draw.baseColorFactor, draw.metallicFactor, draw.roughnessFactor,
            draw.normalScale, draw.alphaCutoff, slots, payload,
            draw.occlusionTextureIndex, draw.occlusionStrength, emission,
            draw.emissiveTextureIndex, draw.prevModelMatrix
        };
    }

    template<bool InlineFactors = false>
    inline void writeGBufferDraws(std::byte* destination, uint32_t firstDrawIndex,
                                 std::span<const shaderio::DrawUniforms> draws)
    {
        for (const auto& draw : draws)
        {
            const auto record = packGBufferDraw<InlineFactors>(draw, firstDrawIndex++);
            std::memcpy(destination, &record, sizeof(record));
            destination += sizeof(record);
        }
    }
}
