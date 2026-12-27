#if defined(HMOBILE_APPLE_TILE) && defined(DEMO_METAL)
#include "hmobile_tile_experiment.h"
#endif
// GBuffer Pass Shader: Output PBR material properties to MRT
// Uses modern descriptor bindings for camera and model matrices
// Vertex format: Position(12) + Normal(12) + TexCoord(8) + Tangent(16) = 48 bytes

#include "shader_io.h"
#include "material_surface.h"
#ifdef HMOBILE_CINEMATIC
#include "hmobile_grove.h"
#endif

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
#ifdef HMOBILE_CINEMATIC
    float2 ground : TEXCOORD5;
#endif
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

[[vk::binding(LBindDrawModelMdi, LSetDraw)]]
StructuredBuffer<DrawUniformsStorage> drawData;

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
#ifdef HMOBILE_CINEMATIC
    output.ground=worldPos.xz;
#endif

    // Pass UV
    output.uv = input.texCoord;

    // Transform normal and tangent to world space
    // For normals/tangents (w=0), we use the same transform without translation
    // Use mul(matrix, vector) for correct M×v transformation
    output.worldNormal = normalize(mul(draw.modelMatrix, float4(input.normal, 0.0)).xyz);
    output.worldTangent = normalize(mul(draw.modelMatrix, float4(input.tangent.xyz, 0.0)).xyz);
    output.tangentW = input.tangent.w;

    return output;
}

struct VertexOutputMdi
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 worldTangent : TEXCOORD2;
    float tangentW : TEXCOORD3;
#ifdef HMOBILE_CINEMATIC
    float2 ground : TEXCOORD5;
    // The cinematic grove and SKN1 actor use geometric normals. For these
    // draws worldTangent.xy carries motion, with a positive tag above +1.
    // Ordinary tangents retain their original sign. Octa uses -3.
#endif
    nointerpolation uint drawIndex : TEXCOORD4;
};

#ifdef HMOBILE_GROVE_OCTA
#include "hmobile_octa.h"
#endif

[shader("vertex")]
#ifdef DEMO_D3D12
VertexOutputMdi vertexMdiMain(VertexInput input)
{
    const uint drawIndex = mdiDrawIndex.drawIndex;
#else
VertexOutputMdi vertexMdiMain(VertexInput input, uint drawIndex : DEMO_DRAW_INSTANCE_SEMANTIC)
{
#endif
#if defined(HMOBILE_CINEMATIC) && defined(MGIP_GPU_SKINNING)
    float4 influences=input.tangent;
    float3 rest=input.position;
#endif
#ifdef MGIP_GPU_SKINNING
    skinVertex(input.position, input.normal, input.tangent);
#endif
    const DrawUniformsStorage mdiDraw = drawData[drawIndex];
#ifdef HMOBILE_GROVE_OCTA
    if (octaTree(mdiDraw))
        return octaVertex(input, drawIndex, mdiDraw);
#endif
    VertexOutputMdi output;

    float4 worldPos = mul(mdiDraw.modelMatrix, float4(input.position, 1.0));
#ifdef HMOBILE_CINEMATIC
    output.ground=worldPos.xz;
    float3 actorMotion=0.;
    if(camera.shadowDirectionAndSlopeBias.y==1. && grovePlant(mdiDraw.alphaMode,mdiDraw.alphaCutoff))
    {
        float3 prior=worldPos.xyz+groveWind(worldPos.xyz,input.position.y,input.texCoord,
                                           mdiDraw.alphaCutoff,camera.shadowDirectionAndSlopeBias.x);
        worldPos.xyz+=groveWind(worldPos.xyz,input.position.y,input.texCoord,
                                mdiDraw.alphaCutoff,camera.shadowConstantBias);
        float4 a=mul(camera.unjitteredViewProjection,worldPos);
        float4 b=mul(camera.prevUnjitteredViewProjection,float4(prior,1.));
        actorMotion=float3((a.xy/max(a.w,.001)-b.xy/max(b.w,.001))*float2(.5,-.5),2.);
    }
#ifdef MGIP_GPU_SKINNING
    if(influences.w<=-2.)
    {
        float4 lanes=float4(influences.xyz,-influences.w-2.);
        uint4 joints=uint4(lanes);
        float4 weights=frac(lanes);
        weights/=max(dot(weights,float4(1.)),1e-6);
        float4x4 prior=skinning.previousPalette[joints.x]*weights.x
                      +skinning.previousPalette[joints.y]*weights.y
                      +skinning.previousPalette[joints.z]*weights.z
                      +skinning.previousPalette[joints.w]*weights.w;
        float4 previousWorld=mul(mdiDraw.modelMatrix,mul(prior,float4(rest,1.)));
        float4 curr=mul(camera.unjitteredViewProjection,worldPos);
        float4 prev=mul(camera.prevUnjitteredViewProjection,previousWorld);
        float2 motion=(curr.xy/max(curr.w,.001)-prev.xy/max(prev.w,.001))*float2(.5,-.5);
        actorMotion=float3(motion,1.);
    }
#endif
#endif
    output.uv = input.texCoord;
    output.worldNormal = normalize(mul(mdiDraw.modelMatrix, float4(input.normal, 0.0)).xyz);
    output.position = mul(camera.viewProjection, worldPos);
#ifdef HMOBILE_CINEMATIC
    if (actorMotion.z > 0.)
    {
        output.worldTangent = float3(actorMotion.xy, 0.);
        output.tangentW = 1. + actorMotion.z;
    }
    else if (mdiDraw.normalTextureIndex < 0)
    {
        output.worldTangent = float3(0.);
        output.tangentW = 1.;
    }
    else
#endif
    {
        output.worldTangent = normalize(mul(mdiDraw.modelMatrix, float4(input.tangent.xyz, 0.0)).xyz);
        output.tangentW = input.tangent.w;
    }
    output.drawIndex = drawIndex;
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
    return sqrt(sqrt(squareRoughness));
}

struct GBufferOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
#ifdef HMOBILE_APPLE_TILE
    float4 tileDepth : SV_Target3;
#endif
};

#ifdef HMOBILE_APPLE_TILE
#ifdef HMOBILE_CINEMATIC
// Rain collects across blocks. World-space noise avoids seams at UV islands.
float waterHash(float2 p)
{
    float3 v=frac(p.xyx*float3(.1031,.1030,.0973));
    v+=dot(v,v.yzx+33.33);
    return frac((v.x+v.y)*v.z);
}
float waterNoise(float2 p)
{
    float2 i=floor(p), f=frac(p);
    f=f*f*(3.-2.*f);
    return lerp(lerp(waterHash(i),waterHash(i+float2(1,0)),f.x),
                lerp(waterHash(i+float2(0,1)),waterHash(i+1.),f.x),f.y);
}
void bistroFinish(float tag, float2 p, inout float3 n, inout float3 base,
                  inout float metallic, inout float rough)
{
    if(tag==.375)
    {
        float t=camera.shadowConstantBias;
        float phase=waterNoise(p*1.9+float2(.0,t*.22));
        float wave=sin(5.1*p.x+6.4*p.y-1.4*t+2.7*phase);
        float crossWave=sin(10.3*p.x-2.7*p.y+.86*t+wave+2.2*phase);
        n=normalize(float3(.018*wave+.009*crossWave,1.,.014*crossWave+.012*sin(7.*p.y-t)));
        // Keep the ripple normal in the hardware reflection pass.
        metallic=.06;
        rough=.105+.035*waterNoise(p*2.1);
        base*=.46+.26*waterNoise(p*.58)+.28*phase;
    }
    if(tag==.34375)
    {
        float fine=waterNoise(p*44.);
        float grit=waterNoise(p*12.6);
        float grain=waterNoise(p*115.);
        float stain=waterNoise(p*3.1);
        base*=(.39+.59*fine+.23*grit+.37*grain)*(.62+.53*stain);
        n=normalize(n+float3(fine-.5,0.,grit-.5)*.31);
        rough=.39+.28*grit+.20*stain;
    }
    if(tag==.0625 || tag==.125)
    {
        float field=.57*waterNoise(p*.57)+.26*waterNoise(p*1.96)+
                    .12*waterNoise(p*6.12)+.05*waterNoise(p*21.3);
        float level=field+.11*(.65-rough)+(tag==.125 ? .14 : 0.);
        float horizontal=smoothstep(.74,.99,n.y);
        float damp=horizontal*smoothstep(.2,.60,level);
        float pool=horizontal*smoothstep(.49,.595,level);
        rough=lerp(clamp(rough,.42,.88),.30,damp);
        rough=lerp(rough,.078,pool);
        n=normalize(lerp(n,float3(0,1,0),pool*.96));
        base*=lerp(float3(1.),float3(.48,.53,.59),damp)*(1.-pool*.52);
        metallic=0.;
    }
    if(tag==.25)
    {
        metallic=max(metallic,.82);
        base=max(base,float3(.28,.265,.24));
        rough=clamp(rough*.8,.135,.46);
    }
}
#endif
// The fourth attachment becomes HDR during lighting. Three exact 8-bit
// chunks survive the FP16 round trip without losing reverse-Z precision.
float4 encodeTileDepth(float depth)
{
    uint bits = asuint(depth);
    return float4(bits & 255u, (bits >> 8) & 255u, (bits >> 16) & 255u, bits >> 24);
}
#endif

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
#ifdef HMOBILE_CINEMATIC
        // A second, filtered octave on near-horizontal surfaces.
        float2 detail = sampleBindlessTexture(normalTextureIndex,input.uv*5.37+float2(.32,.71)).rg*2.-1.;
        nXY += detail*.24*smoothstep(.55,.92,worldNormal.y);
#endif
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
#ifdef HMOBILE_CINEMATIC
    // Recover the coloured conductor response from the legacy specular workflow.
    float3 specular = saturate(mrSample.rgb);
    float metallic = mr.x;
    if(draw.materialWorkflow==1 && draw.metallicRoughnessTextureIndex>=0)
    {
        metallic=smoothstep(.16,.66,max(specular.r,max(specular.g,specular.b)));
        color.rgb=lerp(color.rgb,specular,metallic);
    }
#else
    const float metallic = mr.x;
#endif
    float roughness = mr.y;
#ifdef HMOBILE_CINEMATIC
    if(draw.alphaMode==0)
        bistroFinish(draw.alphaCutoff,input.ground,worldNormal,color.rgb,metallic,roughness);
#endif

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
#ifdef HMOBILE_CINEMATIC
    // GBuffer1 is RGBA16F on iOS. Its AO sign identifies thin surfaces.
    bool foliage=draw.alphaMode==1 && color.g>color.b*1.35 && color.g>.035;
    if(foliage || (draw.alphaMode==0 && draw.alphaCutoff==.03125))
        ao=-max(ao,.001);
#endif
    output.gbuffer1 = float4(encodeNormalOct(worldNormal), metallic, ao);
    output.gbuffer2 = float4(emissive, 0.0);
#ifdef HMOBILE_APPLE_TILE
    output.tileDepth = encodeTileDepth(input.position.z);
#endif
    return output;
}

GBufferOutput shadeMdiSurface(VertexOutputMdi input, bool isFrontFace, bool maskAlpha)
{
    const DrawUniformsStorage draw = drawData[input.drawIndex];
    float4 color = draw.baseColorFactor;
    if(draw.baseColorTextureIndex >= 0)
    {
        uint baseColorTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.baseColorTextureIndex));
        float4 texColor = sampleBindlessTexture(baseColorTextureIndex, input.uv);
        color = float4(texColor.rgb * draw.baseColorFactor.rgb, texColor.a * draw.baseColorFactor.a);
    }

    if (maskAlpha)
    {
        if (!materialAlphaPass(color.a, draw.alphaCutoff))
        {
            DEMO_DISCARD_FRAGMENT();
        }
    }

    float3 worldNormal = normalize(input.worldNormal);
    if(draw.normalTextureIndex >= 0)
    {
        uint normalTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.normalTextureIndex));
        float2 nXY = (sampleBindlessTexture(normalTextureIndex, input.uv).rg * 2.0 - 1.0) * draw.normalScale;
#ifdef HMOBILE_CINEMATIC
        // A second, filtered octave on near-horizontal surfaces.
        float2 detail = sampleBindlessTexture(normalTextureIndex,input.uv*5.37+float2(.32,.71)).rg*2.-1.;
        nXY += detail*.24*smoothstep(.55,.92,worldNormal.y);
#endif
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
    if (!isFrontFace)
    {
        worldNormal = -worldNormal;
    }

    float ao = 1.0;
    float4 mrSample = 1.0f;
    if(draw.metallicRoughnessTextureIndex >= 0)
    {
        uint index = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.metallicRoughnessTextureIndex));
        mrSample = sampleBindlessTexture(index, input.uv);
    }
    const float2 mr = materialMetalRough(uint(draw.materialWorkflow),
        float2(draw.metallicFactor, draw.roughnessFactor), mrSample);
#ifdef HMOBILE_CINEMATIC
    // Recover the coloured conductor response from the legacy specular workflow.
    float3 specular = saturate(mrSample.rgb);
    float metallic = mr.x;
    if(draw.materialWorkflow==1 && draw.metallicRoughnessTextureIndex>=0)
    {
        metallic=smoothstep(.16,.66,max(specular.r,max(specular.g,specular.b)));
        color.rgb=lerp(color.rgb,specular,metallic);
    }
#else
    const float metallic = mr.x;
#endif
    float roughness = mr.y;
#ifdef HMOBILE_CINEMATIC
    if(draw.alphaMode==0)
        bistroFinish(draw.alphaCutoff,input.ground,worldNormal,color.rgb,metallic,roughness);
#endif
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

    GBufferOutput output;
    output.gbuffer0 = float4(color.rgb, filterRoughness(roughness, worldNormal));
#ifdef HMOBILE_CINEMATIC
    // GBuffer1 is RGBA16F on iOS. Its AO sign identifies thin surfaces.
    bool foliage=draw.alphaMode==1 && color.g>color.b*1.35 && color.g>.035;
    if(foliage || (draw.alphaMode==0 && draw.alphaCutoff==.03125))
        ao=-max(ao,.001);
#endif
    output.gbuffer1 = float4(encodeNormalOct(worldNormal), metallic, ao);
#ifdef HMOBILE_CINEMATIC
    // Reserve [2,3] for soil contact occlusion in the grass resolve.
    if(draw.alphaMode==0 && draw.alphaCutoff==.34375)
        output.gbuffer1.a=2.;
    // Bistro DanceSuit has fixed metallic=.1 and no AO map. Use the two
    // free FP16 channels to transport motion to VelocityPass (B>1 tag).
    if(input.tangentW>2.5)
    {
        // Foliage uses a distinct velocity band. The light pass restores
        // dielectric reflectance and wrapped backlighting before shading.
        output.gbuffer1.ba=float2(5.+clamp(input.worldTangent.x*16.,-.99,.99),input.worldTangent.y);
        output.gbuffer0.rgb*=.78+.30*waterNoise(input.ground*.53);
    }
    else if(input.tangentW>1.5)
        output.gbuffer1.ba=float2(2.+clamp(input.worldTangent.x*16.,-.99,.99),input.worldTangent.y);
#endif
    output.gbuffer2 = float4(emissive, 0.0);
#ifdef HMOBILE_APPLE_TILE
    output.tileDepth = encodeTileDepth(input.position.z);
#ifdef HMOBILE_QUAD_DIFFUSE
    // Each FP16 channel exactly stores integers through 2047. Reserve tag 0
    // for non-MDI draws and overflow. A draw selects one material.
    uint tag = input.drawIndex < 4095u ? input.drawIndex + 1u : 0u;
    output.tileDepth += float4(uint4(tag, tag >> 3, tag >> 6, tag >> 9) & 7u) * 256.0;
#endif
#endif
    return output;
}

#ifdef HMOBILE_GROVE_OCTA
#include "hmobile_octa_surface.h"

struct MaskedOutput
{
    float4 gbuffer0 : SV_Target0;
    float4 gbuffer1 : SV_Target1;
    float4 gbuffer2 : SV_Target2;
    float4 tileDepth : SV_Target3;
    float depth : SV_Depth;
};

[shader("fragment")]
MaskedOutput fragmentMdiMain(VertexOutputMdi input, bool isFrontFace : SV_IsFrontFace)
{
    float depth = input.position.z;
    GBufferOutput result;
    if (input.tangentW < -2.)
        result = octaSurface(input,depth);
    else
        result = shadeMdiSurface(input, isFrontFace, alphaTestEnabled);
    return {result.gbuffer0,result.gbuffer1,result.gbuffer2,result.tileDepth,depth};
}
#else
[shader("fragment")]
GBufferOutput fragmentMdiMain(VertexOutputMdi input, bool isFrontFace : SV_IsFrontFace)
{
    return shadeMdiSurface(input, isFrontFace, alphaTestEnabled);
}
#endif

#if defined(MGIP_TILE_DEFERRED) || defined(HMOBILE_APPLE_TILE)
// Only opaque draws may commit depth before the material lookup.
[shader("fragment")]
[earlydepthstencil]
GBufferOutput fragmentOpaqueMain(VertexOutputMdi input, bool isFrontFace : SV_IsFrontFace)
{
    return shadeMdiSurface(input, isFrontFace, false);
}
#endif
