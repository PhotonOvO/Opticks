// GBuffer Pass Shader: Output PBR material properties to MRT
// Uses modern descriptor bindings for camera and model matrices
// The raster LOD variant decodes a two-component octahedral normal.

#include "shader_io.h"
#include "raster_vertex.h"
#include "material_surface.h"

//------------------------------------------------------------------------------
// Input Structures
//------------------------------------------------------------------------------

struct VertexInput
{
    [[vk::location(LVGltfPosition)]] float3 position : POSITION;
    [[vk::location(LVGltfNormal)]]   float3 normal   : NORMAL;
    [[vk::location(LVGltfTexCoord)]] float2 texCoord : TEXCOORD0;
    [[vk::location(LVGltfTangent)]]  float4 tangent  : TANGENT;
};

struct VertexOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 worldTangent : TEXCOORD2;
    float tangentW : TEXCOORD3;
};

//------------------------------------------------------------------------------
// Resource Bindings
//------------------------------------------------------------------------------

// Set 0: Bindless textures (for material sampling)
#if defined(DEMO_METAL)
struct MetalIcbMaterialResources
{
    Texture2D<float4> textures[LMaterialTextureCapacity];
    SamplerState sampler;
};
[[vk::binding(LBindTextures, LSetTextures)]]
ParameterBlock<MetalIcbMaterialResources> materialResources;
float4 sampleBindlessTexture(uint index, float2 uv)
{
    return materialResources.textures[index].Sample(
        materialResources.sampler, uv);
}
#else
[[vk::binding(LBindTextures, LSetTextures)]]
Sampler2D inTexture[LMaterialTextureCapacity];
#define sampleBindlessTexture(index, uv) inTexture[index].Sample(uv)
#endif

// Set 1: Scene-level camera uniform buffer
[[vk::binding(LBindCamera, LSetScene)]]
ConstantBuffer<CameraUniforms> camera;
#ifdef MGIP_GPU_SKINNING
#include "skin_vertex.h"
#endif

// Set 2: Per-draw model matrix (dynamic uniform buffer)
[[vk::binding(LBindDrawModel, LSetDraw)]]
ConstantBuffer<DrawUniforms> draw;

#ifdef MGIP_PACK_GBUFFER_DRAWS
#include "gbuffer_draw.h"
#else
typealias GBufferDraw = DrawUniformsStorage;
#endif
[[vk::binding(LBindDrawModelMdi, LSetDraw)]]
StructuredBuffer<GBufferDraw> drawData;
#ifdef MGIP_OPAQUE_INSTANCING
[[vk::binding(LBindOpaqueInstances, LSetDraw)]]
StructuredBuffer<GPUCullIndirectCommand> instanceMap;
[[vk::constant_id(21)]] const uint groupedOpaque = 0;
#endif

#ifdef DEMO_D3D12
[[vk::push_constant]]
ConstantBuffer<MdiDrawIndexPushConstants> mdiDrawIndex;
#endif

//------------------------------------------------------------------------------
// Specialization Constants
//------------------------------------------------------------------------------

// Alpha test enabled (set at pipeline creation time)
#ifdef DEMO_D3D12
#ifndef DEMO_SPECIALIZATION_0
#define DEMO_SPECIALIZATION_0 0
#endif
static const bool alphaTestEnabled = (DEMO_SPECIALIZATION_0 != 0);
#else
[[vk::constant_id(0)]]
const bool alphaTestEnabled = false;
#endif

//------------------------------------------------------------------------------
// Vertex Shader
//------------------------------------------------------------------------------

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;

    // Transform to clip space using uniform buffers
    // GLM matrices are column-major, HLSL/Slang also uses column-major by default
    // Use mul(matrix, vector) for correct M×v transformation (column vector)
    float4 worldPos = mul(draw.modelMatrix, float4(input.position, 1.0));
    output.position = mul(camera.viewProjection, worldPos);

    // Pass UV
    output.uv = input.texCoord;

    // Transform normal and tangent to world space
    // For normals/tangents (w=0), we use the same transform without translation
    // Use mul(matrix, vector) for correct M×v transformation
    output.worldNormal = normalize(mul(draw.modelMatrix, float4(rasterVertexNormal(input.normal), 0.0)).xyz);
    output.worldTangent = normalize(mul(draw.modelMatrix, float4(input.tangent.xyz, 0.0)).xyz);
    output.tangentW = input.tangent.w;

    return output;
}

#ifdef MGIP_TILE_DEFERRED
// Three signed 10-bit slots (-1 or 0..511) plus the two-bit workflow.
// Shift into the sign bit before extending each index back to int.
uint packMaterialSlots(DrawUniformsStorage material)
{
    static_assert(LMaterialTextureCapacity <= 512 && LGrassBedWorkflow < 4u,
                  "Expand the GBuffer material slots before raising these limits");
    return (uint(material.baseColorTextureIndex) & 0x3ffu)
        | ((uint(material.normalTextureIndex) & 0x3ffu) << 10)
        | ((uint(material.metallicRoughnessTextureIndex) & 0x3ffu) << 20)
        | (uint(material.materialWorkflow) << 30);
}

int unpackMaterialSlot(uint slots, uint shift)
{
    return int(slots << (22u - shift)) >> 22;
}
#endif

#ifdef MGIP_FIXED_WORLD_MDI
[[vk::constant_id(22)]] const uint fixedWorld = 0u;
#endif

struct VertexOutputMdi
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 worldTangent : TEXCOORD2;
    float tangentW : TEXCOORD3;
#ifdef MGIP_TILE_DEFERRED
    // Keep base, normal and metal/roughness descriptors independent of
    // fragment buffer reads. Only tagged draws need AO or emission data.
    nointerpolation uint materialSlots : TEXCOORD4;
#ifdef MGIP_MOBILE_FP16
    nointerpolation uint2 colorMetal : TEXCOORD7;
#else
    nointerpolation float4 baseColor : TEXCOORD7;
#endif
#ifndef MGIP_INLINE_GBUFFER_FACTORS
    nointerpolation float4 surface : TEXCOORD8;
#endif
    nointerpolation uint extraDraw : TEXCOORD9;
    float3 previousClip : TEXCOORD5;
#ifndef MGIP_FRAMEBUFFER_UV
    float2 currentClip : TEXCOORD6;
#endif
#else
    nointerpolation uint drawIndex : TEXCOORD4;
#endif
};

#ifdef MGIP_OPAQUE_PROBE
[[vk::constant_id(11)]]
const uint geometryProbe = 0;
#endif

[shader("vertex")]
#ifdef DEMO_D3D12
VertexOutputMdi vertexMdiMain(VertexInput input)
{
    const uint drawIndex = mdiDrawIndex.drawIndex;
#elif defined(MGIP_OPAQUE_INSTANCING)
VertexOutputMdi vertexMdiMain(VertexInput input, uint packed : SV_StartInstanceLocation,
                             uint logical : SV_InstanceID)
{
    const bool grouped = groupedOpaque != 0u && (packed & 0x40000000u) != 0u;
    const uint drawIndex = grouped ? packed & 0x7fffu : packed;
#else
VertexOutputMdi vertexMdiMain(VertexInput input, uint drawIndex : DEMO_DRAW_INSTANCE_SEMANTIC)
{
#endif
#ifdef MGIP_OPAQUE_PROBE
    if (geometryProbe >= 15u)
    {
        // Only mode 18 rasterizes. The transform control omits card and skin deformation.
        VertexOutputMdi control = {};
        control.position = float4(0, 0, 0, 1);
        if (geometryProbe >= 16u)
            control.position = float4(input.position, 1.0);
        if (geometryProbe >= 17u)
            control.position = mul(camera.viewProjection,
                                   mul(drawData[drawIndex].modelMatrix, control.position));
        return control;
    }
#endif
#ifdef MGIP_TILE_DEFERRED
#ifdef MGIP_GPU_SKINNING
#ifdef MGIP_FIXED_WORLD_MDI
    // skinVertex replaces the tagged tangent, so retain its original classification.
    const bool actorVertex = input.tangent.w <= -2.0;
#endif
    float3 previousLocal = previousSkinPosition(input.position, input.tangent);
#else
    float3 previousLocal = input.position;
#endif
#endif
    input.normal = rasterVertexNormal(input.normal);
#ifdef MGIP_GPU_SKINNING
    skinVertex(input.position, input.normal, input.tangent);
#endif
#ifdef MGIP_OPAQUE_INSTANCING
    // The entire subdraw uses one material, including extraDraw. Only transforms vary.
    GBufferDraw mdiDraw = drawData[drawIndex];
    if (grouped && logical != 0u)
    {
        const uint mapping = (packed >> 15u) & 0x7fffu;
        const uint object = instanceMap[mapping + logical].firstInstance;
        mdiDraw.modelMatrix = drawData[object].modelMatrix;
        mdiDraw.prevModelMatrix = drawData[object].prevModelMatrix;
    }
#else
    const GBufferDraw mdiDraw = drawData[drawIndex];
#endif
    VertexOutputMdi output;

    float4 worldPos = mul(mdiDraw.modelMatrix, float4(input.position, 1.0));
#ifdef MGIP_TILE_DEFERRED
    float4 previousWorld;
#ifdef MGIP_FIXED_WORLD_MDI
    if (fixedWorld != 0u)
    {
        previousWorld = worldPos;
#ifdef MGIP_GPU_SKINNING
        if (actorVertex)
            previousWorld = mul(mdiDraw.modelMatrix, float4(previousLocal, 1.0));
#endif
    }
    else
#endif
        previousWorld = mul(mdiDraw.prevModelMatrix, float4(previousLocal, 1.0));
    // World-space vertical cards. Collapse each tip into its own root
    // continuously, including in the previous frame for SGSR2 and TAAU.
#ifdef MGIP_FIXED_WORLD_MDI
    if (fixedWorld == 0u && input.tangent.w > 2.0)
#else
    if (input.tangent.w > 2.0)
#endif
    {
        float height = input.tangent.w - 2.0;
        float3 rootOffset = float3(0, height, 0);
        float d = length(worldPos.xyz - rootOffset - camera.cameraPosition);
        float prevD = length(mul(camera.prevView, float4(previousWorld.xyz - rootOffset, 1.0)).xyz);
        const float2 range = max(camera.shadowDirectionAndSlopeBias.xy, float2(1.0));
        worldPos.y -= height * smoothstep(range.x * .5, range.x, d);
        previousWorld.y -= height * smoothstep(range.y * .5, range.y, prevD);
    }
    output.previousClip = mul(camera.prevUnjitteredViewProjection, previousWorld).xyw;
#ifndef MGIP_FRAMEBUFFER_UV
    output.currentClip = mul(camera.unjitteredViewProjection, worldPos).xy;
#endif
#endif
    output.position = mul(camera.viewProjection, worldPos);
    output.uv = input.texCoord;
    output.worldNormal = normalize(mul(mdiDraw.modelMatrix, float4(input.normal, 0.0)).xyz);
    output.worldTangent = normalize(mul(mdiDraw.modelMatrix, float4(input.tangent.xyz, 0.0)).xyz);
    output.tangentW = input.tangent.w;
#ifdef MGIP_TILE_DEFERRED
#ifdef MGIP_PACK_GBUFFER_DRAWS
    output.materialSlots = mdiDraw.materialSlots;
#else
    output.materialSlots = packMaterialSlots(mdiDraw);
#endif
#ifdef MGIP_MOBILE_FP16
    // Two 32-bit flat words carry bounded RGB and metallic. Neither
    // coverage nor the gloss-to-roughness conversion is quantized.
    output.colorMetal = uint2(packHalf2x16(mdiDraw.baseColorFactor.rg),
                              packHalf2x16(float2(mdiDraw.baseColorFactor.b, mdiDraw.metallicFactor)));
#ifndef MGIP_INLINE_GBUFFER_FACTORS
    output.surface = float4(mdiDraw.baseColorFactor.a, mdiDraw.roughnessFactor,
                            mdiDraw.normalScale, mdiDraw.alphaCutoff);
#endif
#elif defined(MGIP_INLINE_GBUFFER_FACTORS)
    output.baseColor = float4(mdiDraw.baseColorFactor.rgb, mdiDraw.metallicFactor);
#else
    output.baseColor = mdiDraw.baseColorFactor;
    output.surface = float4(mdiDraw.metallicFactor, mdiDraw.roughnessFactor,
                            mdiDraw.normalScale, mdiDraw.alphaCutoff);
#endif
#ifdef MGIP_PACK_GBUFFER_DRAWS
    output.extraDraw = mdiDraw.extraDraw;
#else
    // A zero tag means AO = 1 and emission = 0. A nonzero factor still needs the
    // original RGB even when the material has no emissive texture.
    const bool extra = mdiDraw.occlusionTextureIndex >= 0 || any(mdiDraw.emissiveFactor.rgb != 0.0);
    output.extraDraw = extra ? drawIndex + 1u : 0u;
#endif
#else
    output.drawIndex = drawIndex;
#endif
    return output;
}

//------------------------------------------------------------------------------
// Fragment Shader (MRT Output)
//------------------------------------------------------------------------------

float2 signNotZero(float2 v)
{
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

float2 encodeNormalOct(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    if(n.z < 0.0)
    {
        n.xy = (1.0 - abs(n.yx)) * signNotZero(n.xy);
    }
    return n.xy * 0.5 + 0.5;
}

// Geometric Specular AA（Kaplanyan 2016 / Tokuyoshi-Kaplanyan 2019，
// 对齐 Filament surface_shading_lit.fs normalFiltering 及其默认参数）。
// 用世界法线的屏幕空间导数估计像素内法线方差并折算进 perceptual roughness：
// 法线变化越剧烈高光越宽越淡，抑制法线贴图细节在 TAA jitter 下的
// 单像素高光闪烁（specular aliasing / firefly）。
// GBuffer 存的是 perceptual roughness（光照端 NDF_GGX 用 a=r²），
// 故按 Filament 在 α=r² 域做加法后开两次方根返回 perceptual 域。
float filterRoughness(float perceptualRoughness, float3 worldNormal)
{
    const float kSpecularAAVariance  = 0.25;  // 上调：jitter 欠采样法线变化幅度更大，需更强折算
    const float kSpecularAAThreshold = 0.4;   // 上调：允许更大的 kernelRoughness 上限以覆盖 13° 摆动
#if defined(DEMO_D3D12) && !defined(DEMO_METAL)
    const float3 du = ddx_fine(worldNormal);
    const float3 dv = ddy_fine(worldNormal);
#else
    const float3 du = ddx(worldNormal);
    const float3 dv = ddy(worldNormal);
#endif
    const float variance = kSpecularAAVariance * (dot(du, du) + dot(dv, dv));
    const float roughness = perceptualRoughness * perceptualRoughness;
    const float kernelRoughness = min(2.0 * variance, kSpecularAAThreshold);
    const float squareRoughness = saturate(roughness * roughness + kernelRoughness);
#ifdef MGIP_TILE_DEFERRED
    // Leave zero for the software grass tag. The lighting pass already
    // enforces a minimum perceptual roughness of .045.
    return max(.045, sqrt(sqrt(squareRoughness)));
#else
    return sqrt(sqrt(squareRoughness));
#endif
}

struct GBufferOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
#ifdef MGIP_TILE_DEFERRED
    float2 velocity : SV_Target3;
#endif
};

[shader("fragment")]
GBufferOutput fragmentMain(
    VertexOutput input,
    bool isFrontFace : SV_IsFrontFace
) {
    // 1. BaseColor: sample texture if available, otherwise use factor
    float4 color = draw.baseColorFactor;
    if(draw.baseColorTextureIndex >= 0)
    {
        uint baseColorTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.baseColorTextureIndex));
        float4 texColor = sampleBindlessTexture(baseColorTextureIndex, input.uv);
        color = float4(texColor.rgb * draw.baseColorFactor.rgb, texColor.a * draw.baseColorFactor.a);
    }
    // 2. Alpha test (specialization constant controlled)
    if (alphaTestEnabled)
    {
        if (!materialAlphaPass(color.a, draw.alphaCutoff))
        {
            DEMO_DISCARD_FRAGMENT();
        }
    }

    // 3. Normal: apply normal mapping if texture available
    float3 worldNormal = normalize(input.worldNormal);

    if(draw.normalTextureIndex >= 0)
    {
        // Reconstruct positive tangent-space Z from XY (exact for standard OpenGL,
        // [0,1]-Z, and BC5 two-channel normal maps), cap extreme crevice slopes,
        // and guard against degenerate tangents.
        uint normalTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.normalTextureIndex));
        float2 nXY = (sampleBindlessTexture(normalTextureIndex, input.uv).rg * 2.0 - 1.0) * draw.normalScale;
        float xy2 = dot(nXY, nXY);
        if (xy2 > 0.85) nXY *= rsqrt(xy2 / 0.85);
        float nZ = sqrt(max(1.0 - dot(nXY, nXY), 1.0e-4));
        float3 tangentNormal = normalize(float3(nXY, nZ));

        float3 N = worldNormal;
        float3 Traw = input.worldTangent - N * dot(N, input.worldTangent);
        float tLen2 = dot(Traw, Traw);
        if (tLen2 > 1.0e-6)
        {
            float3 T = Traw * rsqrt(tLen2);
            float3 B = cross(N, T) * (input.tangentW < 0.0 ? -1.0 : 1.0);
            worldNormal = normalize(tangentNormal.x * T + tangentNormal.y * B + tangentNormal.z * N);
        }
    }

    // Flip normal for back faces (double-sided rendering support)
    if (!isFrontFace)
    {
        worldNormal = -worldNormal;
    }

    // 3. PBR values
    float ao = 1.0;
    float4 mrSample = 1.0f;
    if(draw.metallicRoughnessTextureIndex >= 0)
    {
        uint index = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.metallicRoughnessTextureIndex));
        mrSample = sampleBindlessTexture(index, input.uv);
    }
    const float2 mr = materialMetalRough(uint(draw.materialWorkflow),
        float2(draw.metallicFactor, draw.roughnessFactor), mrSample);
    const float metallic = mr.x;
    const float roughness = mr.y;

    // Sample occlusion texture
    if(draw.occlusionTextureIndex >= 0)
    {
        uint occlusionTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.occlusionTextureIndex));
        float sampledAo = sampleBindlessTexture(occlusionTextureIndex, input.uv).r;
        ao = lerp(1.0, sampledAo, draw.occlusionStrength);
    }

    float3 emissive = draw.emissiveFactor.rgb;
    if(draw.emissiveTextureIndex >= 0)
    {
        uint emissiveTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.emissiveTextureIndex));
        emissive *= sampleBindlessTexture(emissiveTextureIndex, input.uv).rgb;
    }

    // Pack outputs（roughness 经 Geometric Specular AA 调制）
    GBufferOutput output;
    output.gbuffer0 = float4(color.rgb, filterRoughness(roughness, worldNormal));
    output.gbuffer1 = float4(encodeNormalOct(worldNormal), metallic, ao);
    output.gbuffer2 = float4(emissive, 0.0);
#ifdef MGIP_TILE_DEFERRED
    // The mobile tile path uses MDI. Keep the legacy variant initialized.
    output.velocity = float2(0.0);
#endif
    return output;
}

#ifdef MGIP_MOBILE_FP16
typedef half3 SurfaceRGB;
typedef half SurfaceScalar;
#else
typedef float3 SurfaceRGB;
typedef float SurfaceScalar;
#endif

// Vulkan gives each indirect subdraw its own invocation group. In the Android
// tile path both materialSlots and extraDraw come solely from drawData[BaseInstance].
// Per-instance or per-primitive material selection would invalidate this contract.
#if defined(MGIP_DRAW_UNIFORM_TEXTURES) && defined(MGIP_TILE_DEFERRED) && !defined(DEMO_D3D12) && !defined(DEMO_METAL)
#define MDI_TEXTURE_INDEX(index) (index)
#else
#define MDI_TEXTURE_INDEX(index) DEMO_NON_UNIFORM_RESOURCE_INDEX(index)
#endif

GBufferOutput shadeMdiSurface(VertexOutputMdi input, bool isFrontFace, bool maskAlpha, uint probe)
{
#ifdef MGIP_TILE_DEFERRED
    DrawUniformsStorage draw = (DrawUniformsStorage)0;
    draw.baseColorTextureIndex = unpackMaterialSlot(input.materialSlots, 0u);
    draw.normalTextureIndex = unpackMaterialSlot(input.materialSlots, 10u);
    draw.metallicRoughnessTextureIndex = unpackMaterialSlot(input.materialSlots, 20u);
    draw.materialWorkflow = int(input.materialSlots >> 30);
#ifdef MGIP_MOBILE_FP16
    float2 rg = unpackHalf2x16ToFloat(input.colorMetal.x);
    float2 bm = unpackHalf2x16ToFloat(input.colorMetal.y);
#ifdef MGIP_INLINE_GBUFFER_FACTORS
    draw.baseColorFactor.rgb = float3(rg, bm.x);
#else
    draw.baseColorFactor = float4(rg, bm.x, input.surface.x);
#endif
    draw.metallicFactor = bm.y;
#elif defined(MGIP_INLINE_GBUFFER_FACTORS)
    draw.baseColorFactor.rgb = input.baseColor.rgb;
    draw.metallicFactor = input.baseColor.w;
#else
    draw.baseColorFactor = input.baseColor;
    draw.metallicFactor = input.surface.x;
#endif
#ifdef MGIP_INLINE_GBUFFER_FACTORS
    // The sign bit distinguishes an inline FP32 roughness from a record
    // reference. Bit 30 on references enables the optional AO/emission path.
    const uint payload = input.extraDraw;
    input.extraDraw = 0u;
    draw.baseColorFactor.a = 1.0;
    draw.roughnessFactor = asfloat(payload);
    draw.normalScale = 1.0;
    draw.alphaCutoff = 0.5;
    if ((payload & 0x80000000u) != 0u)
    {
        const uint record = payload & 0x3fffffffu;
        const GBufferDraw factors = drawData[record];
        draw.baseColorFactor.a = factors.baseColorFactor.a;
        draw.roughnessFactor = factors.roughnessFactor;
        draw.normalScale = factors.normalScale;
        draw.alphaCutoff = factors.alphaCutoff;
        if ((payload & 0x40000000u) != 0u) input.extraDraw = record + 1u;
    }
#else
    draw.roughnessFactor = input.surface.y;
    draw.normalScale = input.surface.z;
    draw.alphaCutoff = input.surface.w;
#endif
#else
    const DrawUniformsStorage draw = drawData[input.drawIndex];
#endif
#ifdef MGIP_OPAQUE_PROBE
    // Specialize only the opaque entry point. Mode zero is the reference.
    if (probe == 7u || probe == 8u)
    {
        GBufferOutput constantOutput;
        constantOutput.gbuffer0 = float4(0.5, 0.5, 0.5, 0.6);
        constantOutput.gbuffer1 = float4(0.5, 0.5, 0.0, 1.0);
        constantOutput.gbuffer2 = 0.0;
        constantOutput.velocity = 0.0;
        return constantOutput;
    }
    if (probe == 1u || probe == 6u) draw.baseColorTextureIndex = -1;
    if (probe == 3u || probe == 6u) draw.metallicRoughnessTextureIndex = -1;
    if (probe == 4u || probe == 6u) input.extraDraw = 0u;
    // On grass beds the normal slot is a color texture. Preserve it for mode 2.
    if (probe == 6u || (probe == 2u && uint(draw.materialWorkflow) != LGrassBedWorkflow))
        draw.normalTextureIndex = -1;
    if (probe == 6u && uint(draw.materialWorkflow) == LGrassBedWorkflow)
        draw.materialWorkflow = 0;
#endif
    uint workflow = uint(draw.materialWorkflow);
    // LDR RGB can be evaluated at half precision. Keep the alpha test
    // in full precision so a cutout never changes coverage.
    SurfaceRGB color = SurfaceRGB(draw.baseColorFactor.rgb);
    float alpha = draw.baseColorFactor.a;
    if(draw.baseColorTextureIndex >= 0)
    {
        const uint slot = uint(draw.baseColorTextureIndex);
        float4 texColor;
#if defined(MGIP_ALPHA_UNIFORM_BASE) && defined(MGIP_TILE_DEFERRED) && !defined(DEMO_D3D12) && !defined(DEMO_METAL)
        // The cutout test and color read use the same subdraw-wide material slot.
        if (maskAlpha)
            texColor = sampleBindlessTexture(slot, input.uv);
        else
#endif
            texColor = sampleBindlessTexture(MDI_TEXTURE_INDEX(slot), input.uv);
        color *= SurfaceRGB(texColor.rgb);
        alpha *= texColor.a;
    }

    if (maskAlpha)
    {
        if (!materialAlphaPass(alpha, draw.alphaCutoff))
        {
            DEMO_DISCARD_FRAGMENT();
        }
    }

    float3 worldNormal = normalize(input.worldNormal);
    if(draw.normalTextureIndex >= 0)
    {
        uint normalTextureIndex = MDI_TEXTURE_INDEX(uint(draw.normalTextureIndex));
        float3 layer = sampleBindlessTexture(normalTextureIndex, input.uv).rgb;
#ifdef MGIP_TILE_DEFERRED
        // The grass bed repurposes the normal slot for the turf color.
        if (workflow == LGrassBedWorkflow)
        {
            color = lerp(SurfaceRGB(layer), color, SurfaceScalar(.18));
            workflow = 0u;
        }
#ifdef MGIP_OPAQUE_PROBE
        else if (probe == 9u)
        {
            // Keep the texture fetch live while bypassing tangent-space reconstruction.
            worldNormal = float3(layer.rg * 2.0 - 1.0, 1.0);
        }
#endif
        else
#endif
        {
            float2 nXY = (layer.rg * 2.0 - 1.0) * draw.normalScale;
            float xy2 = dot(nXY, nXY);
#ifdef MGIP_TILE_DEFERRED
            // Clamping XY also determines Z. The resulting vector is already
            // unit length, so the final world-space normalize is sufficient.
            nXY *= rsqrt(max(1.0, xy2 * (1.0 / 0.85)));
            float3 tangentNormal = float3(nXY, sqrt(1.0 - min(xy2, 0.85)));
#else
            if (xy2 > 0.85) nXY *= rsqrt(xy2 / 0.85);
            float nZ = sqrt(max(1.0 - dot(nXY, nXY), 1.0e-4));
            float3 tangentNormal = normalize(float3(nXY, nZ));
#endif
            float3 N = worldNormal;
            float3 Traw = input.worldTangent - N * dot(N, input.worldTangent);
            float tLen2 = dot(Traw, Traw);
            if (tLen2 > 1.0e-6)
            {
                float3 T = Traw * rsqrt(tLen2);
                float3 B = cross(N, T) * (input.tangentW < 0.0 ? -1.0 : 1.0);
                worldNormal = normalize(tangentNormal.x * T + tangentNormal.y * B + tangentNormal.z * N);
            }
        }
    }
    if (!isFrontFace)
    {
        worldNormal = -worldNormal;
    }

    SurfaceScalar ao = SurfaceScalar(1.0);
    float4 mrSample = 1.0f;
    if(draw.metallicRoughnessTextureIndex >= 0)
    {
        uint index = MDI_TEXTURE_INDEX(uint(draw.metallicRoughnessTextureIndex));
        mrSample = sampleBindlessTexture(index, input.uv);
    }
    const float2 mr = materialMetalRough(workflow,
        float2(draw.metallicFactor, draw.roughnessFactor), mrSample);
    const float metallic = mr.x;
    const float roughness = mr.y;
    float3 emissive = 0.0;
#ifdef MGIP_TILE_DEFERRED
    if (input.extraDraw != 0u)
#endif
    {
#ifdef MGIP_TILE_DEFERRED
        const GBufferDraw extra = drawData[input.extraDraw - 1u];
#else
        const DrawUniformsStorage extra = draw;
#endif
        if (extra.occlusionTextureIndex >= 0)
        {
            uint occlusionTextureIndex = MDI_TEXTURE_INDEX(uint(extra.occlusionTextureIndex));
            SurfaceScalar sampledAo = SurfaceScalar(sampleBindlessTexture(occlusionTextureIndex, input.uv).r);
            ao = lerp(SurfaceScalar(1.0), sampledAo, SurfaceScalar(extra.occlusionStrength));
        }

        emissive = extra.emissiveFactor.rgb;
        if (extra.emissiveTextureIndex >= 0)
        {
            uint emissiveTextureIndex = MDI_TEXTURE_INDEX(uint(extra.emissiveTextureIndex));
            emissive *= sampleBindlessTexture(emissiveTextureIndex, input.uv).rgb;
        }
    }

    GBufferOutput output;
    output.gbuffer0 = float4(float3(color), filterRoughness(roughness, worldNormal));
#ifdef MGIP_OPAQUE_PROBE
    if (probe == 5u) output.gbuffer0.a = max(roughness, .045);
#endif
    output.gbuffer1 = float4(encodeNormalOct(worldNormal), metallic, float(ao));
    output.gbuffer2 = float4(emissive, 0.0);
#ifdef MGIP_TILE_DEFERRED
#ifdef MGIP_FRAMEBUFFER_UV
    // The Vulkan tile viewport covers the render target at (0,0). The
    // fragment position already includes the pixel-center offset.
    float2 currentUv = input.position.xy * camera.framebufferToUnjitteredUv.xy
                     + camera.framebufferToUnjitteredUv.zw;
#else
    // Perspective-correct interpolation, then divide. SV_Position.w is
    // reciprocal clip W. Projection jitter never contributes to motion.
    float2 currentUv = demoNdcToFramebufferUv(input.currentClip * input.position.w);
#endif
    float2 previousUv = demoNdcToFramebufferUv(input.previousClip.xy / max(1e-5, input.previousClip.z));
    output.velocity = input.previousClip.z > 1e-5 ? clamp(currentUv - previousUv, -2.0, 2.0) : float2(2.0);
#endif
    return output;
}

#undef MDI_TEXTURE_INDEX

[shader("fragment")]
GBufferOutput fragmentMdiMain(VertexOutputMdi input, bool isFrontFace : SV_IsFrontFace)
{
    return shadeMdiSurface(input, isFrontFace, alphaTestEnabled, 0u);
}

#ifdef MGIP_TILE_DEFERRED
#ifdef MGIP_OPAQUE_PROBE
[[vk::constant_id(9)]]
const uint opaqueProbe = 0;
#endif
// Only opaque draws may commit depth before the material lookup.
[shader("fragment")]
[earlydepthstencil]
GBufferOutput fragmentOpaqueMain(VertexOutputMdi input, bool isFrontFace : SV_IsFrontFace)
{
#ifdef MGIP_OPAQUE_PROBE
    // Keep one linked VS/FS pair while changing material work at runtime.
    const uint probe = opaqueProbe == 35u ? uint(camera.shadowDirectionAndSlopeBias.z) : opaqueProbe;
    GBufferOutput result = shadeMdiSurface(input, isFrontFace, false, probe);
    if (opaqueProbe == 10u) result.velocity = 0.0;
    return result;
#else
    return shadeMdiSurface(input, isFrontFace, false, 0u);
#endif
}
#endif
