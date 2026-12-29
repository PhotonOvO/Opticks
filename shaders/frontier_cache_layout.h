#ifndef FRONTIER_CACHE_LAYOUT
#define FRONTIER_CACHE_LAYOUT
#ifdef __cplusplus
#include <cstdint>
namespace demo::frontier_cache {
using uint=std::uint32_t;
#define CACHE_CONST inline constexpr
#else
#define CACHE_CONST static const
#endif
CACHE_CONST uint cellBytes=64u, cellMinSlots=64u, cellMaxSlots=262144u;
CACHE_CONST uint cellLifetime=16u, cellHistory=32u;
CACHE_CONST uint cellCounters=192u;
#ifdef __cplusplus
struct alignas(16) Cell {
    std::int32_t grid[3];
    uint instance;
    uint features, samplesAge;
    uint reach;
    uint nomination;
    float outgoing[3], variance;
    uint octants[4];
};
static_assert(sizeof(Cell)==cellBytes && alignof(Cell)==16);
static_assert(uint64_t(cellMaxSlots)*2*cellBytes<=UINT32_MAX);
}
#endif
#undef CACHE_CONST
#endif
