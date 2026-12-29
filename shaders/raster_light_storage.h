#ifndef OPTICKS_RASTER_LIGHT_STORAGE
#define OPTICKS_RASTER_LIGHT_STORAGE
#include "shader_io.h"

// A native MSL float3 occupies 16 bytes. Keep the CPU's 64-byte record
// stride for both cluster construction and deferred lighting.
#ifdef DEMO_METAL
struct RasterLightStorage
{
    float4 positionIntensity;
    float4 colorRange;
    float4 directionInner;
    uint4 typeOuter;
};

LightData decodeRasterLight(RasterLightStorage record)
{
    LightData light = (LightData)0;
    light.positionOrDirection = record.positionIntensity.xyz;
    light.intensity = record.positionIntensity.w;
    light.color = record.colorRange.xyz;
    light.range = record.colorRange.w;
    light.spotDirection = record.directionInner.xyz;
    light.spotInnerAngle = record.directionInner.w;
    light.lightType = record.typeOuter.x;
    light.spotOuterAngle = asfloat(record.typeOuter.y);
    return light;
}
#else
typedef LightData RasterLightStorage;
LightData decodeRasterLight(RasterLightStorage record) { return record; }
#endif
#endif
