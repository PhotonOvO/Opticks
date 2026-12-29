#ifndef FRONTIER_GUIDE_LAYOUT
#define FRONTIER_GUIDE_LAYOUT
#ifdef __cplusplus
#include <cstdint>
namespace demo::frontier_guide {
using uint=std::uint32_t;
#define GUIDE_CONST inline constexpr
#else
#define GUIDE_CONST static const
#endif
GUIDE_CONST uint guideSlots=32768u, guideTrials=65536u, guideCounters=256u;
GUIDE_CONST uint guideBytes=96u, guideTrialBytes=64u, guideBins=32u;
GUIDE_CONST uint guideLifetime=32u, guideHistory=256u;
#ifdef __cplusplus
struct alignas(16) Distribution {
    std::int32_t grid[3];
    uint instance;
    uint normal, observations, age, head;
    std::uint16_t weights[guideBins];
};
struct alignas(16) Trial {
    std::int32_t grid[3];
    uint instance;
    uint normal, bin, next, value;
    float prefix[4], throughput[4];
};
static_assert(sizeof(Distribution)==guideBytes && sizeof(Trial)==guideTrialBytes);
static_assert(guideTrials*uint64_t(65535)<=UINT32_MAX);
}
#endif
#undef GUIDE_CONST
#endif
