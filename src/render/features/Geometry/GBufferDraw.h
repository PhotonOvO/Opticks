#pragma once

#include "../../resources/ShaderInterop.h"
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
        return {
            draw.modelMatrix, draw.baseColorFactor, draw.metallicFactor, draw.roughnessFactor,
            draw.normalScale, draw.alphaCutoff, slots, extra ? drawIndex + 1u : 0u,
            draw.occlusionTextureIndex, draw.occlusionStrength, emission,
            draw.emissiveTextureIndex, draw.prevModelMatrix
        };
    }

    inline void writeGBufferDraws(std::byte* destination, uint32_t firstDrawIndex,
                                 std::span<const shaderio::DrawUniforms> draws)
    {
        for (const auto& draw : draws)
        {
            const auto record = packGBufferDraw(draw, firstDrawIndex++);
            std::memcpy(destination, &record, sizeof(record));
            destination += sizeof(record);
        }
    }
}
