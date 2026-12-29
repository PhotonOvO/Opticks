#ifndef OPTICKS_FRONTIER_OUTPUT
#define OPTICKS_FRONTIER_OUTPUT
// Mirrors frontierOutputs in FeatureCatalog. One definition of raw radiance
// and material guides for both primary-visibility frontends and both light paths.
static const uint kOutputDirect = 1;
static const uint kOutputDiffuseGI = 2;
static const uint kOutputReflection = 3;
static const uint kOutputEmission = 4;
static const uint kOutputAlbedo = 5;
static const uint kOutputNormal = 6;
static const uint kOutputRoughness = 7;
static const uint kOutputMetallic = 8;
static const uint kOutputDepth = 9;
static const uint kOutputRaw = 10;
static const uint kOutputSun = 11;
static const uint kOutputLocal = 12;
static const uint kOutputMotion = 13;
static const uint kOutputTransmission = 14;
static const uint kOutputF0 = 15;

// The GBuffer and compact material bin both preserve the auxiliary half.
// The negative values encode specular-glossiness. Positive values reserve
// part of the diffuse lobe for thin transmission.
float3 frontierSpecularF0(float aux, float3 albedo, float metallic)
{
    // Layered surfaces use -8 for HybridRT primary lookup. Raster shades the base layer.
    if (aux >= 0.0 || aux == -8.0) return lerp(float3(0.04), albedo, metallic);
    uint code = f32tof16(-aux);
    if (code >= 0x5c00u) {
        float root = float(code-0x5c00u)/4095.f;
        return lerp(float3(root*root),albedo,metallic);
    }
    if (code >= 0x4c00u) {
        float neutral = float(code - 0x4c00u) / 4095.f;
        return float3(neutral * neutral);
    }
    uint q = code - 1024u;
    float3 f = float3(q & 31u, (q >> 5) & 31u, q >> 10) / float3(31,31,15);
    return f * f;
}

float3 frontierOutput(uint channel, float3 direct, float3 indirect, float3 emission,
                      float3 base, float3 normal, float roughness, float metallic,
                      float viewDepth, float2 velocity, float transmission, float3 specularF0)
{
    switch(channel)
    {
        // Sun vs local and diffuse vs specular are isolated at the producer.
        case kOutputDirect: case kOutputSun: case kOutputLocal: return direct;
        case kOutputDiffuseGI: case kOutputReflection: return indirect;
        case kOutputEmission: return emission;
        case kOutputAlbedo: return base;
        case kOutputNormal: return normal * 0.5 + 0.5;
        case kOutputRoughness: return float3(roughness);
        case kOutputMetallic: return float3(metallic);
        case kOutputDepth: return float3(viewDepth);
        case kOutputMotion: return float3(velocity, 0.0);
        case kOutputTransmission: return float3(transmission);
        case kOutputF0: return specularF0;
        default: return direct + indirect + emission;
    }
}
#endif
