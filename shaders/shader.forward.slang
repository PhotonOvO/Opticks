// Forward Pass Shader: Render transparent objects with alpha blending
// Used for BLEND alpha mode materials

#include "shader_io.h"

//------------------------------------------------------------------------------
// Specialization constant (consistent with GBuffer, but not used)
//------------------------------------------------------------------------------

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
#ifdef HMOBILE_CINEMATIC
    float3 worldPosition : TEXCOORD3;
#endif
};

struct VertexOutputMdi
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
#ifdef HMOBILE_CINEMATIC
    float3 worldPosition : TEXCOORD3;
#endif
    nointerpolation uint drawIndex : TEXCOORD2;
};

//------------------------------------------------------------------------------
// Resource Bindings (same as GBuffer)
//------------------------------------------------------------------------------

#if defined(DEMO_METAL)
struct MetalIcbMaterialResources
{
    Texture2D<float4> textures[LMaterialTextureCapacity];
    SamplerState sampler;
};
[[vk::binding(LBindTextures, LSetTextures)]]
ParameterBlock<MetalIcbMaterialResources> materialResources;
DemoMetalSampler2D getBindlessTexture(uint index)
{
    return makeDemoMetalSampler2D(
        materialResources.textures[index], materialResources.sampler);
}
#else
[[vk::binding(LBindTextures, LSetTextures)]]
Sampler2D inTexture[LMaterialTextureCapacity];
#define getBindlessTexture(index) inTexture[index]
#endif

[[vk::binding(LBindCamera, LSetScene)]]
ConstantBuffer<CameraUniforms> camera;
#if defined(DEMO_METAL) && defined(MGIP_GPU_SKINNING)
// Keep the shared Metal geometry buffer slots aligned with the opaque pipelines.
#include "skin_vertex.h"
#endif

[[vk::binding(LBindDrawModel, LSetDraw)]]
ConstantBuffer<DrawUniforms> draw;

[[vk::binding(LBindDrawModelMdi, LSetDraw)]]
StructuredBuffer<DrawUniformsStorage> drawData;

#ifdef DEMO_D3D12
[[vk::push_constant]]
ConstantBuffer<MdiDrawIndexPushConstants> mdiDrawIndex;
#endif

//------------------------------------------------------------------------------
// Vertex Shader
//------------------------------------------------------------------------------

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;

    // Transform to clip space
    float4 worldPos = mul(draw.modelMatrix, float4(input.position, 1.0));
    output.position = mul(camera.viewProjection, worldPos);
#ifdef HMOBILE_CINEMATIC
    output.worldPosition = worldPos.xyz;
#endif

    // Pass UV
    output.uv = input.texCoord;

    // Transform normal to world space
    output.worldNormal = normalize(mul(draw.modelMatrix, float4(input.normal, 0.0)).xyz);

    return output;
}

[shader("vertex")]
#ifdef DEMO_D3D12
VertexOutputMdi vertexMdiMain(VertexInput input)
{
    const uint drawIndex = mdiDrawIndex.drawIndex;
#else
VertexOutputMdi vertexMdiMain(VertexInput input, uint drawIndex : DEMO_DRAW_INSTANCE_SEMANTIC)
{
#endif
#if defined(DEMO_METAL) && defined(MGIP_GPU_SKINNING)
    skinVertex(input.position, input.normal, input.tangent);
#endif
    VertexOutputMdi output;
    const DrawUniformsStorage mdiDraw = drawData[drawIndex];

    float4 worldPos = mul(mdiDraw.modelMatrix, float4(input.position, 1.0));
    output.position = mul(camera.viewProjection, worldPos);
#ifdef HMOBILE_CINEMATIC
    output.worldPosition = worldPos.xyz;
#endif
    output.uv = input.texCoord;
    output.worldNormal = normalize(mul(mdiDraw.modelMatrix, float4(input.normal, 0.0)).xyz);
    output.drawIndex = drawIndex;

    return output;
}

//------------------------------------------------------------------------------
// Fragment Shader (Output with alpha for blending)
#ifdef HMOBILE_CINEMATIC
#include "hmobile_quality_glass.h"
#endif
//------------------------------------------------------------------------------

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    // BaseColor sampling
#ifdef HMOBILE_CINEMATIC
    if (draw.baseColorTextureIndex>=0 && draw.alphaCutoff<=.0625)
        return bistroGlass(input.worldPosition,input.worldNormal,uint(draw.baseColorTextureIndex),draw.baseColorFactor.a,1.);
#endif
    float4 color = draw.baseColorFactor;
    if(draw.baseColorTextureIndex >= 0)
    {
        uint baseColorTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.baseColorTextureIndex));
        float4 texColor = getBindlessTexture(baseColorTextureIndex).Sample(input.uv);
        color = float4(texColor.rgb * draw.baseColorFactor.rgb, texColor.a * draw.baseColorFactor.a);
    }

    // Output with alpha (blending handled by pipeline state)
    return color;
}

#ifdef HMOBILE_CINEMATIC
struct ForwardOutputs
{
    float4 color : SV_Target0;
    float4 reflectionSurface : SV_Target1;
};
[shader("fragment")]
ForwardOutputs fragmentMdiMain(VertexOutputMdi input)
#else
[shader("fragment")]
float4 fragmentMdiMain(VertexOutputMdi input) : SV_Target
#endif
{
    const DrawUniformsStorage mdiDraw = drawData[input.drawIndex];

#ifdef HMOBILE_CINEMATIC
    ForwardOutputs outputs;
    outputs.reflectionSurface=0;
    if (mdiDraw.baseColorTextureIndex>=0 && mdiDraw.alphaCutoff<=.0625)
    {
        float3 n=normalize(input.worldNormal);
        if(dot(n,camera.cameraPosition-input.worldPosition)<0.) n=-n;
        n/=max(dot(abs(n),float3(1.)),1e-5);
        float2 oct=n.xy;
        if(n.z<0.) oct=(1.-abs(n.yx))*float2(n.x>=0?1.:-1.,n.y>=0?1.:-1.);
        // Negative metallic encodes window depth. Alpha one replaces the
        // previous layer in transparent draw order. Opaque depth is untouched.
        outputs.reflectionSurface=float4(oct*.5+.5,-input.position.z,1.);
        outputs.color=bistroGlass(input.worldPosition,input.worldNormal,uint(mdiDraw.baseColorTextureIndex),
                           mdiDraw.baseColorFactor.a,mdiDraw.alphaCutoff==.03125 ? .16 : 1.);
        return outputs;
    }
#endif
    float4 color = mdiDraw.baseColorFactor;
    if(mdiDraw.baseColorTextureIndex >= 0)
    {
        uint baseColorTextureIndex = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(mdiDraw.baseColorTextureIndex));
        float4 texColor = getBindlessTexture(baseColorTextureIndex).Sample(input.uv);
        color = float4(texColor.rgb * mdiDraw.baseColorFactor.rgb, texColor.a * mdiDraw.baseColorFactor.a);
    }

#ifdef HMOBILE_CINEMATIC
    outputs.color=color;
    return outputs;
#else
    return color;
#endif
}
