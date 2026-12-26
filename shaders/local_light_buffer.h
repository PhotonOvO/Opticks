#ifndef OPTICKS_LOCAL_LIGHT_BUFFER
#define OPTICKS_LOCAL_LIGHT_BUFFER
#include "shader_io.h"

// Native MSL float3 takes a 16-byte slot. The CPU packs a scalar after
// each 12-byte vector, so read four explicit 16-byte lanes per light.
#ifdef DEMO_METAL
struct StoredLocalLight
{
    float4 positionIntensity;
    float4 colorRange;
    float4 directionInner;
    uint4 typeOuterPadding;
};
LightData unpackLocalLight(StoredLocalLight src)
{
    LightData light = {};
    light.positionOrDirection = src.positionIntensity.xyz;
    light.intensity = src.positionIntensity.w;
    light.color = src.colorRange.xyz;
    light.range = src.colorRange.w;
    light.spotDirection = src.directionInner.xyz;
    light.spotInnerAngle = src.directionInner.w;
    light.lightType = src.typeOuterPadding.x;
    light.spotOuterAngle = asfloat(src.typeOuterPadding.y);
    return light;
}
#else
typedef LightData StoredLocalLight;
LightData unpackLocalLight(StoredLocalLight src) { return src; }
#endif
#endif
