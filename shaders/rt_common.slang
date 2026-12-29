// rt_common.slang — shared GPU geometry/material structs, barycentric vertex
// interpolation, Ray Cone mip estimation, and inline RayQuery Alpha-Test helpers
// reused by RTGI, Pure RT Reflection, Stochastic Direct Lighting, and RTAO.
#ifndef RT_COMMON_SLANG
#define RT_COMMON_SLANG

#include "shader_io.h"

static const uint kRTBindlessMaterialTextureCapacity = 512u;

// Per-instance geometry + fallback material record indexed by CommittedInstanceID().
// Must match demo::RTInstanceShading in render/scene/GPUGeometryMaterialDB.h (112 bytes).
struct RTInstance
{
    float4 baseColor;   // rgb albedo factor
    float4 material;    // x metallic, y roughness, z emissiveStrength, w alphaMode
    float4 emissive;    // rgb emissiveFactor
    uint4  geometry;    // x vertexByteOffset, y indexByteOffset, z stride, w flags(bit0 valid)
    float4 normalRow0;  // xyz inverse-transpose rows, w world translation
    float4 normalRow1;
    float4 normalRow2;
};

// Unified PBR material record indexed by CommittedInstanceID().
// Must match demo::GPUMaterialData in render/gpu_scene/GPUGeometryMaterialDB.h (144 bytes).
struct RTMaterialData
{
    float4 baseColorFactor;
    float4 emissiveFactor;    // rgb + emissiveStrength
    float4 pbrFactors;        // x=metallic, y=roughness, z=normalScale, w=occlusionStrength
    float4 alphaAndWorkflow;  // x=alphaCutoff, y=alphaMode, z=materialWorkflow, w=flags
    int4   textureIndices0;   // x=baseColor, y=normal, z=metallicRoughness, w=occlusion
    int4   textureIndices1;   // x=emissive, y=coat normal, zw=reserved
    float4 optical;           // coat strength, roughness, IOR, thickness
    float4 sigma;             // inverse attenuation length, coat normal scale
    int4   layerTextures;     // transmission, coat, coat roughness, thickness
};

// Interpolates triangle UV from the packed RT vertex/index arenas.
// Vertex layout (48B stride): Position(0..11), Normal(12..23), UV(24..31), Tangent(32..47).
float2 rtInterpolateUV(RTInstance inst, uint primIndex, float2 bary,
                       ByteAddressBuffer vertexArena, ByteAddressBuffer indexArena)
{
    if ((inst.geometry.w & 1u) == 0u)
        return float2(0.0f, 0.0f);
    const uint indexBase = inst.geometry.y + primIndex * 12u;
    const uint i0 = indexArena.Load(indexBase);
    const uint i1 = indexArena.Load(indexBase + 4u);
    const uint i2 = indexArena.Load(indexBase + 8u);
    const uint stride = inst.geometry.z;
    const uint vbase = inst.geometry.x;
    const float2 uv0 = asfloat(vertexArena.Load2(vbase + i0 * stride + 24u));
    const float2 uv1 = asfloat(vertexArena.Load2(vbase + i1 * stride + 24u));
    const float2 uv2 = asfloat(vertexArena.Load2(vbase + i2 * stride + 24u));
    const float w0 = 1.0f - bary.x - bary.y;
    return uv0 * w0 + uv1 * bary.x + uv2 * bary.y;
}

// Transform the glTF tangent by the forward transform reconstructed from inverse-transpose rows.
float3 rtMappedNormal(RTInstance inst, uint primitive, float2 bary, float3 n, float3 texel, float scale,
                      ByteAddressBuffer vertices, ByteAddressBuffer indices)
{
    if ((inst.geometry.w & 1u) == 0u || inst.geometry.z < 48u) return n;
    uint3 ids = indices.Load3(inst.geometry.y + primitive * 12u);
    uint3 offsets = inst.geometry.x + ids * inst.geometry.z + 32u;
    float4 t = asfloat(vertices.Load4(offsets.x)) * (1.0f - bary.x - bary.y)
             + asfloat(vertices.Load4(offsets.y)) * bary.x + asfloat(vertices.Load4(offsets.z)) * bary.y;
    float3 a = inst.normalRow0.xyz, b = inst.normalRow1.xyz, c = inst.normalRow2.xyz;
    float det = dot(a, cross(b,c));
    if (abs(det) < 1e-20f || abs(t.w) < 1e-6f) return n;
    float3 tangent = float3(dot(cross(b,c),t.xyz), dot(cross(c,a),t.xyz), dot(cross(a,b),t.xyz)) / det;
    tangent -= n * dot(n,tangent);
    if (dot(tangent,tangent) < 1e-12f) return n;
    tangent = normalize(tangent);
    float3 bitangent = cross(n,tangent) * sign(det*t.w);
    float3 local = (texel * 2.0f - 1.0f) * float3(scale,scale,1.0f);
    if (dot(local,local) < 1e-10f) return n;
    return normalize(local.x*tangent + local.y*bitangent + local.z*n);
}

// Interpolates world-space normal and UV from the packed RT vertex/index arenas.
void rtInterpolateNormalAndUV(RTInstance inst, uint primIndex, float2 bary, float3 rayDir,
                              ByteAddressBuffer vertexArena, ByteAddressBuffer indexArena,
                              out float3 outNormalWS, out float2 outUV)
{
    outNormalWS = -rayDir;
    outUV = float2(0.0f, 0.0f);
    if ((inst.geometry.w & 1u) == 0u)
        return;

    const uint indexBase = inst.geometry.y + primIndex * 12u;
    const uint i0 = indexArena.Load(indexBase);
    const uint i1 = indexArena.Load(indexBase + 4u);
    const uint i2 = indexArena.Load(indexBase + 8u);
    const uint stride = inst.geometry.z;
    const uint vbase = inst.geometry.x;

    const float3 n0 = asfloat(vertexArena.Load3(vbase + i0 * stride + 12u));
    const float3 n1 = asfloat(vertexArena.Load3(vbase + i1 * stride + 12u));
    const float3 n2 = asfloat(vertexArena.Load3(vbase + i2 * stride + 12u));
    const float2 uv0 = asfloat(vertexArena.Load2(vbase + i0 * stride + 24u));
    const float2 uv1 = asfloat(vertexArena.Load2(vbase + i1 * stride + 24u));
    const float2 uv2 = asfloat(vertexArena.Load2(vbase + i2 * stride + 24u));

    const float w0 = 1.0f - bary.x - bary.y;
    outUV = uv0 * w0 + uv1 * bary.x + uv2 * bary.y;

    const float3 nLocal = n0 * w0 + n1 * bary.x + n2 * bary.y;
    float3 nWorld = float3(
        dot(inst.normalRow0.xyz, nLocal),
        dot(inst.normalRow1.xyz, nLocal),
        dot(inst.normalRow2.xyz, nLocal));
    if (dot(nWorld, nWorld) > 1e-12f)
    {
        nWorld = normalize(nWorld);
        if (dot(nWorld, -rayDir) < 0.0f)
            nWorld = -nWorld; // double-sided consistency
        outNormalWS = nWorld;
    }
}

// Conservative Ray Cone mip approximation for secondary hits (prevents texture
// cache thrashing and specular/diffuse sparkling without screen-space ddx/ddy).
float rtComputeRayConeMip(float hitDistance, float roughness)
{
    const float spread = max(roughness * roughness * 0.25f, 0.002f);
    const float footprint = max(hitDistance * spread * 64.0f, 1.0f);
    return clamp(log2(footprint), 0.0f, 8.0f);
}

#endif // RT_COMMON_SLANG
