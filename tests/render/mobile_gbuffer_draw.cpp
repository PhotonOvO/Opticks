#include "../../src/render/features/Geometry/GBufferDraw.h"
#include "../../src/render/features/Geometry/FixedWorld.h"
#include <array>
#include <bit>
#include <cmath>

int main()
{
    shaderio::DrawUniforms d{};
    d.occlusionTextureIndex = -1;
    d.emissiveTextureIndex = -1;
    d.emissiveFactor = glm::vec4(0, 0, 0, 1);
    d.modelMatrix = glm::mat4(1.0f);
    d.prevModelMatrix = glm::mat4(2.0f);
    d.baseColorFactor = glm::vec4(0.3f, 0.25f, 0.7f, 0.915f);
    d.metallicFactor = 0.32f;
    d.roughnessFactor = 0.64f;
    d.normalScale = 1.51f;
    d.alphaCutoff = 0.601f;
    d.occlusionStrength = 0.72f;
    const auto decode = [](uint32_t packed, unsigned shift) {
        return int32_t(packed << (22 - shift)) >> 22;
    };
    for (int i = -1; i < shaderio::LMaterialTextureCapacity; ++i)
    {
        d.baseColorTextureIndex = i;
        d.normalTextureIndex = i < 0 ? 0 : 510 - i;
        d.metallicRoughnessTextureIndex = i % 2 == 0 ? -1 : i;
        d.materialWorkflow = (i + 1) % 3;
        const auto packed = demo::packGBufferDraw(d, 9);
        if (decode(packed.materialSlots, 0) != i ||
            decode(packed.materialSlots, 10) != d.normalTextureIndex ||
            decode(packed.materialSlots, 20) != d.metallicRoughnessTextureIndex ||
            int(packed.materialSlots >> 30) != d.materialWorkflow || packed.extraDraw != 0)
            return 1;
    }

    using Record = shaderio::GBufferDraw;
    std::array<Record, 4> target{};
    target.front().extraDraw = target.back().extraDraw = 42;
    std::array draws{d, d};
    draws[0].occlusionTextureIndex = 0;
    draws[1].emissiveFactor.y = 1.5f;
    draws[1].emissiveTextureIndex = 14;
    demo::writeGBufferDraws(reinterpret_cast<std::byte*>(target.data() + 1), 19, draws);
    if (target.front().extraDraw != 42 || target.back().extraDraw != 42 ||
        target[1].extraDraw != 20 || target[2].extraDraw != 21)
        return 2;
    const auto& a = target[1];
    if (a.modelMatrix != d.modelMatrix || a.prevModelMatrix != d.prevModelMatrix ||
        a.baseColorFactor != d.baseColorFactor || a.metallicFactor != d.metallicFactor ||
        a.roughnessFactor != d.roughnessFactor || a.normalScale != d.normalScale ||
        a.alphaCutoff != d.alphaCutoff || a.occlusionTextureIndex != 0 ||
        a.occlusionStrength != d.occlusionStrength || target[2].emissiveFactor.y != 1.5f ||
        target[2].emissiveTextureIndex != 14)
        return 3;
    draws[1].emissiveTextureIndex = -1;
    if (demo::packGBufferDraw(draws[1], 0).extraDraw != 1) return 4;

    d.baseColorFactor.a = 1.0f;
    d.normalScale = 1.0f;
    d.alphaCutoff = 0.5f;
    for (float roughness : {0.f, 0.81f, 1.f, 2.f})
    {
        d.roughnessFactor = roughness;
        if (demo::packGBufferDraw<true>(d, 15).extraDraw != std::bit_cast<uint32_t>(roughness))
            return 5;
    }
    for (auto field : {&d.normalScale, &d.baseColorFactor.a, &d.alphaCutoff})
    {
        const float value = *field;
        *field = std::nextafter(value, 0.f);
        if (demo::packGBufferDraw<true>(d, 0).extraDraw != 0x80000000u) return 6;
        *field = value;
    }
    d.roughnessFactor = -0.f;
    if (demo::packGBufferDraw<true>(d, 3).extraDraw != 0x80000003u) return 7;
    demo::writeGBufferDraws<true>(reinterpret_cast<std::byte*>(target.data() + 1), 19, draws);
    if (target[1].extraDraw != 0xc0000013u || target[2].extraDraw != 0xc0000014u ||
        target.front().extraDraw != 42 || target.back().extraDraw != 42) return 8;

    using demo::fixed_world::stationary;
    if (stationary(std::span<const shaderio::DrawUniforms>{}) || stationary(draws)) return 9;
    for (auto& row : draws) row.prevModelMatrix = row.modelMatrix;
    if (!stationary(draws)) return 10;
    // A dirty range can introduce or retire motion for a single object.
    draws.back().prevModelMatrix[3][3] = std::nextafter(1.f, 2.f);
    if (stationary(draws)) return 11;
    draws.back().prevModelMatrix = draws.back().modelMatrix;
    if (!stationary(draws)) return 12;
    draws.front().prevModelMatrix[0][1] = -0.f;
    if (stationary(draws)) return 13;

    using demo::fixed_world::noCardTips;
    const std::array<float, 12> tangents{1, 0, 0, 1, 0, 1, 0, -1, 4, 8, 9, -2.25f};
    if (!noCardTips(tangents) || !noCardTips({}) || noCardTips(std::span{tangents}.first<11>())) return 14;
    auto card = tangents;
    card[7] = std::nextafter(2.f, 3.f);
    if (noCardTips(card)) return 15;
    return 0;
}
