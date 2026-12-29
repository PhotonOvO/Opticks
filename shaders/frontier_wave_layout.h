#ifndef FRONTIER_WAVE_LAYOUT
#define FRONTIER_WAVE_LAYOUT

// Byte-addressed storage, shared by Slang and the host. No native float3 or
// bool array strides cross the API. All payloads consist of 16-byte rows.
#ifdef __cplusplus
#include <cstdint>
#include <cstddef>
namespace demo::frontier_wave {
using uint = std::uint32_t;
#define WAVE_FN inline constexpr
#define WAVE_CONST inline constexpr
#else
#define WAVE_FN
#define WAVE_CONST static const
#endif
WAVE_CONST uint waveLimit = 262144u;
WAVE_CONST uint waveHeaderBytes = 64u;
WAVE_CONST uint waveIndexBytes = 16u; // ping, pong, shadow, hit/miss
WAVE_CONST uint wavePathOffset = 0u;
WAVE_CONST uint waveVertexOffset = 208u;
WAVE_CONST uint waveHitOffset = 352u;
// Shading consumes an intersection before publishing shadow work for that
// lane. Neither queue survives the barrier to the next intersection pass.
WAVE_CONST uint waveLightOffset = waveHitOffset;
WAVE_CONST uint waveVisitOffset = 68u;
WAVE_CONST uint waveSumOffset = 416u;
WAVE_CONST uint waveSlotStride = 464u;
WAVE_CONST uint waveMetricsBytes = 1280u;
WAVE_CONST uint waveCounterBase = 32u;
WAVE_CONST uint budgetCounters = 288u;
WAVE_CONST uint closureCounters = 310u;
WAVE_CONST uint waveDepthCounters = 16u;
WAVE_CONST uint waveDispatchBase = 160u;
WAVE_CONST uint waveGroupSize = 64u;
WAVE_CONST uint waveTraceArgs = 0u, waveHitArgs = 16u, waveMissArgs = 32u, waveShadowArgs = 48u;
WAVE_CONST uint waveArgumentBytes = 64u;
WAVE_CONST uint wavePrepareHits = 25u, wavePrepareShadows = 26u;
WAVE_CONST uint waveGenerate = 16u, waveIntersect = 17u, waveShade = 18u;
WAVE_CONST uint waveShadow = 19u, waveAdvance = 20u, waveReduce = 21u;
WAVE_CONST uint wavePrepare = 22u, waveClear = 23u, waveMiss = 24u;
WAVE_FN uint waveSlot(uint capacity,uint index)
{
    return waveHeaderBytes+capacity*waveIndexBytes+index*waveSlotStride;
}
WAVE_FN uint waveBytes(uint capacity)
{
    return waveSlot(capacity,capacity);
}

#ifdef __cplusplus
// Mirror the shader pack and unpack functions, including the fields needed
// after a batch changes queue order. Float bit patterns use asuint/asfloat.
struct alignas(16) Row { uint x,y,z,w; };
struct alignas(16) Path {
    Row pixelSampleDepthRng, originEvent, directionPdf, throughputMass;
    Row mediaCountVisit, mediaIds, radianceDistance, motionCacheKey;
    Row areaCacheLocation, prefixOctant, prefixWeightReachX, cacheGridReachY, viewReachZ;
};
struct alignas(16) Surface {
    Row positionDistance, geometricInstance, normalRoughness, baseMetal, emissionPrimitive;
    Row f0Transmission, coatNormalWeight, absorptionThickness, medium;
};
struct alignas(16) Hit { Row instancePrimitiveDistanceU, vPadding; };
struct alignas(16) Lights { Row sunDirection, sunRadiance, localDirection, localRadiance; };
struct alignas(16) Sum { Row signalDistance, areaSamples, motionRng; };
struct alignas(16) Slot {
    Path path;
    Surface vertex;
    union { Hit hit; Lights lights; };
    Sum sum;
};
static_assert(sizeof(Row)==16 && alignof(Slot)==16 && sizeof(Path)==208);
static_assert(offsetof(Slot,path)==wavePathOffset && offsetof(Slot,vertex)==waveVertexOffset);
static_assert(offsetof(Slot,hit)==waveHitOffset && offsetof(Slot,lights)==waveLightOffset);
static_assert(offsetof(Slot,sum)==waveSumOffset && sizeof(Slot)==waveSlotStride);
static_assert(sizeof(Surface)==144 && waveSlotStride+waveIndexBytes==480);
static_assert(offsetof(Path,mediaCountVisit)+offsetof(Row,y)==waveVisitOffset);
static_assert(waveCounterBase+8*waveDepthCounters<=waveDispatchBase);
static_assert((waveDispatchBase+8*4)*4<=waveMetricsBytes && waveShadowArgs+12<=waveArgumentBytes);
static_assert(waveBytes(waveLimit)<UINT32_MAX && waveLimit/waveGroupSize<65536);
static_assert(waveBytes(waveLimit)==uint64_t(waveHeaderBytes)+
              uint64_t(waveLimit)*(sizeof(Slot)+waveIndexBytes));

// px offsets are encoded as a negative, exactly representable multiple of
// 64 in position.w. Stage, depth, sample, component, capacity occupy 24 bits.
constexpr uint opcode(uint phase,uint depth,uint sample,bool glossy,uint capacity) {
    return phase|(depth<<5)|(sample<<7)|(uint(glossy)<<10)|((capacity/64-1)<<11);
}
static_assert(opcode(wavePrepareShadows,3,7,true,waveLimit)<(1u<<24));
constexpr uint slots(uint64_t pixels,uint requested) {
    if(!pixels || pixels>0x10000000ull || requested<64 || requested>waveLimit)return 0;
    uint rounded=uint((pixels+63u)&~uint64_t(63));
    return rounded<requested ? rounded : requested&~63u;
}
}
#endif
#undef WAVE_FN
#undef WAVE_CONST
#endif
