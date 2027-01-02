#include "../../src/render/gpu_scene/RasterVertexOrder.h"
#include "../../src/render/gpu_scene/OpaqueGroups.h"

#include <array>
#include <cstdio>

using namespace demo::raster_vertex;

int main()
{
    static_assert(stride == 40 && sourceStride == 48);
    // Include both poles, the four fold edges and all octants.
    float worst = 0;
    for (int i = -20; i <= 20; ++i)
    for (int j = -20; j <= 20; ++j)
    for (int k = -20; k <= 20; ++k)
    {
        if (!i && !j && !k) continue;
        float src[12] = {1, -2, 3, float(i), float(j), float(k), 5.23f, -11.75f, 123, 77, 0.11f, 0.89f};
        uint8_t dst[stride];
        const auto* bytes = reinterpret_cast<const uint8_t*>(src);
        demo::raster_vertex::copy(dst, bytes, 1);
        if (std::memcmp(dst, bytes, 12) || std::memcmp(dst + 16, bytes + 24, 24)) return 1;

        // Mirror the vertex fetch, shader unfold and final normalization.
        int16_t oct[2];
        std::memcpy(oct, dst + 12, sizeof(oct));
        float x = oct[0] / 32767.f, y = oct[1] / 32767.f;
        float z = 1 - std::abs(x) - std::abs(y);
        float t = std::max(-z, 0.f);
        x += x >= 0 ? -t : t;
        y += y >= 0 ? -t : t;
        float len = std::sqrt(x*x + y*y + z*z);
        float ref = std::sqrt(float(i*i + j*j + k*k));
        float error = std::hypot(x/len - i/ref, y/len - j/ref, z/len - k/ref);
        if (!(error < 0.00008f)) return 2;
        worst = std::max(worst, error);
    }
    std::printf("Worst normal chord error: %.8f\n", worst);

    // Vertex 3 duplicates 0. Vertex 4 differs only by UV. Vertex 5
    // contributes to bounds but is absent from every index range.
    std::array<uint8_t, sourceStride * 6> src{};
    src[sourceStride] = 1;
    src[sourceStride * 2] = 2;
    src[sourceStride * 4 + 24] = 3;
    src[sourceStride * 5] = 4;
    const uint32_t base[] = {0, 1, 2, 3, 4, 1};
    const uint32_t derived[] = {4, 2, 1, 0, 2, 1, 3, 1, 2};
    FetchOrder order;
    if (!order.build(src, 6, base, derived, 3)) return 3;
    if (order.vertices.size() != 5 * sourceStride || order.indices.size() != 15 ||
        order.indices[0] != order.indices[3] || order.indices[6] != 0 ||
        order.indices[7] != 1 || order.indices[8] != 2 || order.vertices[4 * sourceStride] != 4)
        return 4;
    for (std::size_t i = 0; i < order.indices.size(); ++i)
    {
        auto old = i < 6 ? base[i] : derived[i - 6];
        auto id = order.indices[i];
        if (id >= 5 || std::memcmp(src.data() + old * sourceStride,
                                  order.vertices.data() + id * sourceStride, sourceStride))
            return 5;
    }
    const uint32_t bad[] = {6, 1, 2};
    if (order.build(src, 6, base, bad, 3) || order.build(src, 6, base, derived, 12) ||
        order.build(src, 6, base, derived, 0)) return 6;

    OpaqueGroups groups;
    auto alternate = src;
    alternate[17] ^= 1;
    const uint32_t differentLod[] = {4, 2, 1, 0, 2, 1, 3, 2, 1};
    const uint32_t differentOrder[] = {0, 2, 1, 3, 4, 1};
    const auto group = groups.find(7, src, std::as_bytes(std::span(base)), derived);
    const auto duplicate = src;
    if (!group || groups.find(7, duplicate, std::as_bytes(std::span(base)), derived) != group ||
        groups.find(8, src, std::as_bytes(std::span(base)), derived) == group ||
        groups.find(7, alternate, std::as_bytes(std::span(base)), derived) == group ||
        groups.find(7, src, std::as_bytes(std::span(differentOrder)), derived) == group ||
        groups.find(7, src, std::as_bytes(std::span(base)), differentLod) == group ||
        groups.find(7, {}, std::as_bytes(std::span(base)), derived) != 0 ||
        groups.find(7, src, {}, derived) != 0) return 7;

    OpaqueUploads uploads;
    const auto ib = std::as_bytes(std::span(base));
    const auto otherOrder = std::as_bytes(std::span(differentOrder));
    auto uv = src, tangent = src;
    uv[24] ^= 1;
    tangent[47] ^= 1;
    if (uploads.owner(91, 7, src, ib, derived, 3) != 91 ||
        uploads.owner(11, 7, src, ib, derived, 6) != 11 ||
        uploads.owner(12, 7, src, ib, differentLod, 3) != 12 ||
        uploads.owner(13, 7, src, otherOrder, derived, 3) != 13 ||
        uploads.owner(14, 7, uv, ib, derived, 3) != 14 ||
        uploads.owner(15, 7, tangent, ib, derived, 3) != 15 ||
        uploads.owner(16, 8, src, ib, derived, 3) != 16 ||
        uploads.owner(17, 7, duplicate, ib, derived, 3) != 91 ||
        uploads.owner(18, 7, duplicate, ib, derived, 6) != 11 ||
        uploads.owner(19, 7, src, ib, {}, 0) != 19 ||
        uploads.owner(20, 7, src, ib, {}, 0) != 19 ||
        uploads.owner(21, 7, {}, ib, {}, 0) != 21) return 8;
    return 0;
}
