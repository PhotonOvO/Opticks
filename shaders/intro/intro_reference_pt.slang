// intro_reference_pt.slang - the built-in accumulating reference path tracer (T016 entry point).
//
// Contract: specs/002-rtxpt-hybrid-pipeline/contracts/intro-frame-schedule.md (C-FS-2)
// Mirrors Rtxpt/Shaders/IntroSample/IntroPathTracer.hlsl in role: an unbiased-in-the-limit tracer that
// runs on the same scene, the same grouped light list and the same helpers as the real-time steps, so
// comparing the two needs no external renderer and no unit conversion.
//
// Primary visibility and UV differentials are reconstructed from the ray and
// object-local triangle. No raster visibility or denoised values are inputs.
#define INTRO_REFERENCE_ENABLED 1

#include "../shader_io.h"
#include "../rt_common.slang"
#include "../material_surface.h"
#include "intro_common.slang"
#include "intro_hit_lighting.slang"
#include "intro_reference.slang"

// Binding layout follows the MSC root-signature ABI the other RT kernels use: one descriptor table
// per resource kind, each enumerated 0..N-1 inside its own space (space 0 SRV, 1 UAV, 2 sampler, 3 CBV).
// rhi/metal/MetalMscDescriptorBridge builds exactly these four tables, so:
//   SRV  0 scene TLAS, 1 instance records (RTInstance), 2 environment, 3 grouped lights,
//        4 vertex arena, 5 index arena, 6 material records (RTMaterialData),
//        7 point lights, 8 spot lights,
//        16..527 bindless material textures
//   UAV  0 accumulation
//   SMP  0 linear sampler
// and the C++ side must mirror that order in its ArgumentLayouts. A mismatch here is silent at
// runtime - the dispatch succeeds and reads whatever happens to be in the slot.
[[vk::binding(0, 0)]]  RaytracingAccelerationStructure introScene       DEMO_REGISTER(t0);
[[vk::binding(1, 0)]]  StructuredBuffer<RTInstance>    introInstances   DEMO_REGISTER(t1);
[[vk::binding(2, 0)]]  Texture2D<float4>               introEnvironment DEMO_REGISTER(t2);
[[vk::binding(3, 0)]]  StructuredBuffer<LightData>    introPointLights DEMO_REGISTER(t3);
[[vk::binding(7, 0)]]  StructuredBuffer<LightData>    introSpotLights  DEMO_REGISTER(t7);
[[vk::binding(4, 0)]]  ByteAddressBuffer               introVertexArena DEMO_REGISTER(t4);
[[vk::binding(5, 0)]]  ByteAddressBuffer               introIndexArena  DEMO_REGISTER(t5);
[[vk::binding(6, 0)]]  StructuredBuffer<RTMaterialData> introMaterials  DEMO_REGISTER(t6);
// P0-2 emissive-instance list (built by GPUGeometryMaterialDB). float4 + uvec4 only, so the MSL and
// HLSL strides agree (rhi/metal/README.md, "Struct layout hazard").
struct IntroEmissiveLight
{
    float4 emissive;   // rgb = emitted radiance (factor * strength)
    uint4 meta;        // x = instanceId, y = triangleCount, zw = asuint(selection probability, CDF)
};
[[vk::binding(9, 0)]]  StructuredBuffer<IntroEmissiveLight> introEmissiveLights DEMO_REGISTER(t9);
[[vk::binding(16, 0)]] Texture2D<float4>               introBindlessTextures[kRTBindlessMaterialTextureCapacity] DEMO_REGISTER(t16);
#ifndef FRONTIER_HYBRID
[[vk::binding(0, 1)]]  RWTexture2D<float4>             introAccum       DEMO_REGISTER(u0);
#endif
[[vk::binding(0, 2)]]  SamplerState                    introLinear      DEMO_REGISTER(s0);
#ifndef FRONTIER_HYBRID
[[vk::binding(1, 2)]]  SamplerState                    introCoverage    DEMO_REGISTER(s1);
#endif

#include "../frontier_virtual.h"
struct IntroReferenceConstants
{
    float4 cameraPosition;      // xyz, w = furnaceMode (0=normal, 1=white, 2=tinted (1,0.25,0.25))
    float4 cameraForward;       // xyz, w = tanHalfFovY
    float4 cameraRight;         // xyz, w = aspect
    float4 sunDirection;        // xyz = to-light, w = intensity
    float4 sunColor;            // rgb, w = bindlessTexCount (0 = factor fallback)
    float4 params0;             // x = accumulatedSamples, y = maxBounces, z = maxDiffuseBounces, w = restarted
    float4 params1;             // x = fireflyThreshold, y = samplesPerDispatch, z = environment yaw, w = envIntensity
    float4 extentAndInv;        // xy = extent, zw = 1/extent
    float4 params2;             // x = pointLightCount, y = spotLightCount,
                                // z = diagnostic term-disable mask (bit0 sun NEE, bit1 local lights,
                                //     bit2 specular in sun NEE), w = forceDiffuseOnly
    // Sun model shared with the real-time direct path (`stochastic`/ReSTIR DI). Both must use the same
    // angular radius: the real-time path samples a sun *disc* and clamps the specular lobe width to it,
    // while this tracer used a delta light, so their penumbra and specular sun response could not agree.
#ifdef FRONTIER_HYBRID
    float4x4 inverseViewProjection;
#endif
    float4 params3;             // x = sunAngularRadius (radians, 0 = delta light), y = emissiveLightCount
};
[[vk::push_constant]] ConstantBuffer<IntroReferenceConstants> introConst;

float2 introDirectionToEquirect(float3 d)
{
    d = normalize(d);
    const float u = atan2(d.z, d.x) / (2.0 * kIntroPi) + 0.5;
    const float v = asin(clamp(d.y, -1.0, 1.0)) / kIntroPi + 0.5;
    // Clamp V away from 0/1 so a repeat sampler wraps longitude U seamlessly without pole wrap.
    return float2(u, clamp(1.0 - v, 0.0005, 0.9995));
}

// Cone sample of the sun disc, identical in distribution to `sampleSunConeDirection`
// (rt_direct_light.slang) so the reference and the real-time direct path cannot disagree on the sun's
// angular extent - the penumbra width and the specular sun response both depend on it.
float3 introSampleSunCone(float3 sunDir, float angularRadius, float2 u)
{
    if (angularRadius <= 1e-5f)
    {
        return sunDir;
    }
    const float r = sqrt(saturate(u.x)) * tan(angularRadius);
    const float phi = 6.28318530718f * u.y;
    float3 b1;
    float3 b2;
    introBranchlessONB(sunDir, b1, b2);
    return normalize(sunDir + b1 * (r * cos(phi)) + b2 * (r * sin(phi)));
}

float3 introEnvironmentRadiance(float3 d)
{
    if (introConst.params1.w <= 0.0f) return float3(0.0f);
    float2 uv = introDirectionToEquirect(d);
    uv.x -= introConst.params1.z / (2.0f*kIntroPi);
    const float4 s = introEnvironment.SampleLevel(introLinear, uv, 0.0);
    return max(s.rgb, float3(0.0, 0.0, 0.0)) * max(introConst.params1.w, 0.0);
}

// Equal solid-angle cells in (azimuth, y). Sample a coarse mip for proposal
// weights only. The integrand always uses full-resolution environment radiance.
float3 skyDirection(uint cell, float2 u)
{
    float phi = ((float(cell % 8u)+u.x)/8.0f-0.5f)*2.0f*kIntroPi;
    float y = (float(cell/8u)+u.y)*0.5f-1.0f;
    float r = sqrt(saturate(1.0f-y*y));
    return float3(r*cos(phi),y,r*sin(phi));
}

float skyWeight(uint cell)
{
    float2 uv = introDirectionToEquirect(skyDirection(cell,float2(0.5f)));
    uv.x -= introConst.params1.z / (2.0f*kIntroPi);
    float3 color = introEnvironment.SampleLevel(introLinear,uv,8.0f).rgb;
    return max(dot(color,float3(0.2126f,0.7152f,0.0722f)),1e-5f);
}

float skyPdf(float3 d, float weightSum)
{
    uint column = min(uint(introDirectionToEquirect(d).x*8.0f),7u);
    uint row = min(uint(saturate(d.y*0.5f+0.5f)*4.0f),3u);
    return (0.1f + 28.8f*skyWeight(row*8u+column)/weightSum)/(4.0f*kIntroPi);
}

struct IntroHit
{
    bool hit;
    float t;
    uint instance;
    uint primitive;
#ifdef FRONTIER_HYBRID
    float2 hitBary;
#endif
    float3 position;
    bool frontFace;
    float3 geoNormal;
    float3 shadingNormal;
    float3 albedo;
    float3 emissive;
    float transmission;
    float coat,coatRoughness,ior,thickness;
    float3 coatNormal;
    float3 absorption;
    float eta; // eta_i / eta_t, including nested boundaries
    float3 specularF0;
    bool specGloss;
    float roughness;
    float metallic;
};

float3 introTriangleGeoNormal(RTInstance inst, uint primIndex, float3 rayDir)
{
    if ((inst.geometry.w & 1u) == 0u)
    {
        return normalize(-rayDir);
    }
    const uint indexBase = inst.geometry.y + primIndex * 12u;
    const uint i0 = introIndexArena.Load(indexBase);
    const uint i1 = introIndexArena.Load(indexBase + 4u);
    const uint i2 = introIndexArena.Load(indexBase + 8u);
    const uint stride = inst.geometry.z;
    const uint vbase = inst.geometry.x;
    const float3 p0 = asfloat(introVertexArena.Load3(vbase + i0 * stride));
    const float3 p1 = asfloat(introVertexArena.Load3(vbase + i1 * stride));
    const float3 p2 = asfloat(introVertexArena.Load3(vbase + i2 * stride));
    const float3 geoLocal = cross(p1 - p0, p2 - p0);
    float3 geoWorld = float3(
        dot(inst.normalRow0.xyz, geoLocal),
        dot(inst.normalRow1.xyz, geoLocal),
        dot(inst.normalRow2.xyz, geoLocal));
    if (dot(geoWorld, geoWorld) <= 1e-12f)
    {
        return normalize(-rayDir);
    }
    return normalize(geoWorld);
}

// The vertex arena is object-local. Recover the world transform from
// the normal matrix and the translation stored alongside its rows.
float3 emitterPosition(RTInstance inst, float3 local)
{
    float3 a = inst.normalRow0.xyz, b = inst.normalRow1.xyz, c = inst.normalRow2.xyz;
    float determinant = dot(a, cross(b,c));
    float3 t = float3(inst.normalRow0.w, inst.normalRow1.w, inst.normalRow2.w);
    if (abs(determinant) < 1e-20f) return t;
    return t + float3(dot(cross(b,c),local), dot(cross(c,a),local), dot(cross(a,b),local)) / determinant;
}

void emitterTriangle(RTInstance inst, uint tri, out float3 p0, out float3 p1, out float3 p2)
{
    uint3 offsets = inst.geometry.x + introIndexArena.Load3(inst.geometry.y + tri * 12u) * inst.geometry.z;
    p0 = emitterPosition(inst, asfloat(introVertexArena.Load3(offsets.x)));
    p1 = emitterPosition(inst, asfloat(introVertexArena.Load3(offsets.y)));
    p2 = emitterPosition(inst, asfloat(introVertexArena.Load3(offsets.z)));
}

// Project two neighbouring camera rays onto *this* triangle's plane. This
// remains valid at silhouettes and does not trace or read adjacent pixels.
struct RayFootprint { float2 dx,dy; float mip; };
RayFootprint textureFootprint(RTInstance inst, uint tri, float3 dir, float t, uint bounce)
{
    RayFootprint g=(RayFootprint)0;
    g.mip=bounce==0 ? 0 : rtComputeRayConeMip(t,.5);
#ifndef FRONTIER_HYBRID
    if(bounce==0 && (inst.geometry.w&1u)){
        float3 a,b,c;
        emitterTriangle(inst,tri,a,b,c);
        float3 u=b-a,v=c-a,n=cross(u,v);
        float area2=dot(n,n);
        if(area2<1e-25)return g;
        float3 f=introConst.cameraForward.xyz,r=introConst.cameraRight.xyz;
        float scale=dot(dir,f)*2*introConst.cameraForward.w*introConst.extentAndInv.w;
        float3 rx=dir+r*scale,ry=dir-cross(r,f)*scale;
        float nx=dot(n,rx),ny=dot(n,ry);
        if(min(abs(nx),abs(ny))<1e-12)return g;
        float3 dx=t*(rx*(dot(n,dir)/nx)-dir),dy=t*(ry*(dot(n,dir)/ny)-dir);
        uint3 offsets=inst.geometry.x+introIndexArena.Load3(inst.geometry.y+tri*12u)*inst.geometry.z+24;
        float2 uv=asfloat(introVertexArena.Load2(offsets.x));
        float2 du=asfloat(introVertexArena.Load2(offsets.y))-uv,dv=asfloat(introVertexArena.Load2(offsets.z))-uv;
        float3 gu=cross(v,n)/area2,gv=cross(n,u)/area2;
        g.dx=du*dot(gu,dx)+dv*dot(gv,dx);
        g.dy=du*dot(gu,dy)+dv*dot(gv,dy);
        g.mip=-1;
    }
#endif
    return g;
}
float4 rayTexel(int index,float2 uv,RayFootprint g,bool coverageOnly=false)
{
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
    if(vtImage(uint(index)))return vtSample(uint(index),uv,g.dx,g.dy,g.mip,coverageOnly);
#endif
    uint slot=NonUniformResourceIndex(uint(index));
#ifndef FRONTIER_HYBRID
    if(g.mip<0){
        // Cutout coverage depends on anisotropy, even with identical UV
        // derivatives. Keep the radiance and environment sampler separate.
        if(coverageOnly)return introBindlessTextures[slot].SampleGrad(introCoverage,uv,g.dx,g.dy);
        return introBindlessTextures[slot].SampleGrad(introLinear,uv,g.dx,g.dy);
    }
#endif
    return introBindlessTextures[slot].SampleLevel(introLinear,uv,g.mip);
}

float3 mappedHitNormal(RTInstance inst,uint tri,float2 bary,float3 n,float2 xy)
{
    if(!(inst.geometry.w&1u) || inst.geometry.z<48u)return n;
    uint3 o=inst.geometry.x+introIndexArena.Load3(inst.geometry.y+tri*12u)*inst.geometry.z+32;
    float4 t=materialTangent(asfloat(introVertexArena.Load4(o.x)))*(1-bary.x-bary.y)
            +materialTangent(asfloat(introVertexArena.Load4(o.y)))*bary.x
            +materialTangent(asfloat(introVertexArena.Load4(o.z)))*bary.y;
    float3x3 m=float3x3(inst.normalRow0.xyz,inst.normalRow1.xyz,inst.normalRow2.xyz);
    float sign=orientation(m);
    float3 tangent=unitOrZero(mul(materialCofactor(m),t.xyz))*sign;
    return materialMappedNormal(n,float4(tangent,t.w*sign),xy);
}

uint materialTextureCount()
{
    return min(uint(max(introConst.sunColor.w,0.f)+.5f)&32767u,kRTBindlessMaterialTextureCapacity);
}

float4 layerSample(int slot,float2 uv,RayFootprint g)
{
    if(slot<0 || vtSlot(uint(slot))>=materialTextureCount())return 1;
    return rayTexel(slot,uv,g);
}

bool introAcceptAlphaTest(uint instanceId, uint primIndex, float2 bary, float3 dir,float t,uint bounce)
{
    const uint texCount = materialTextureCount();
    if (introConst.sunColor.w < 0)
    {
        return true;
    }
    uint instCount = 0u, instStride = 0u;
    introInstances.GetDimensions(instCount, instStride);
    if (instanceId >= instCount)
    {
        return true;
    }
    const RTMaterialData mat = introMaterials[instanceId];
    const uint alphaMode = uint(mat.alphaAndWorkflow.y + 0.5f);
    if (alphaMode == 0u)
    {
        return true;
    }
    if (alphaMode == 2u)
    {
        return false; // transparent blend geometry does not block opaque/shadow rays
    }
    float alpha = mat.baseColorFactor.a;
    const int baseTex = mat.textureIndices0.x;
    if (baseTex >= 0 && vtSlot(uint(baseTex)) < texCount && vtSlot(uint(baseTex)) < kRTBindlessMaterialTextureCapacity)
    {
        const RTInstance inst = introInstances[instanceId];
        const float2 uv = rtInterpolateUV(inst, primIndex, bary, introVertexArena, introIndexArena);
        alpha *= rayTexel(baseTex,uv,textureFootprint(inst,primIndex,dir,t,bounce),true).a;
    }
    return materialAlphaPass(alpha, mat.alphaAndWorkflow.x);
}

struct FrontierIntersection {
    uint instance,primitive;
    float t;
    float2 bary;
};

FrontierIntersection traceIntersection(float3 origin,float3 dir,uint bounce=1u,float tmin=0,float tmax=0)
{
    FrontierIntersection result=(FrontierIntersection)0;
    result.instance=0xffffffffu;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tmin;
#ifdef FRONTIER_HYBRID
    ray.TMax = bounce==0 ? 1.e4f : introConst.params1.x;
#else
    ray.TMax = 1.0e4;
#endif
    if(tmax>0)ray.TMax=tmax;
    // RayQuery stays local to this function: MSC requires it.
#ifdef FRONTIER_SIMPLE_OPAQUE
    // Only opaque triangles in this TLAS. No procedural or alpha
    // candidates can suspend traversal and require a second Proceed.
    static const uint queryFlags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES;
    RayQuery<queryFlags> q;
    q.TraceRayInline(introScene,queryFlags,0xFF,ray);
    q.Proceed();
#else
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(introScene, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            if (introAcceptAlphaTest(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                                     q.CandidateTriangleBarycentrics(),dir,q.CandidateTriangleRayT(),bounce))
            {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }
#endif
    if(q.CommittedStatus()==COMMITTED_TRIANGLE_HIT){
        result.instance=q.CommittedInstanceID();
        result.primitive=q.CommittedPrimitiveIndex();
        result.t=q.CommittedRayT();
        result.bary=q.CommittedTriangleBarycentrics();
    }
    return result;
}

IntroHit shadeIntersection(FrontierIntersection intersection,float3 origin,float3 dir,uint bounce)
{
    IntroHit h=(IntroHit)0;
    h.specularF0=-1;
    h.ior=1.5;
    h.eta=1/1.5;
    h.t=1e9;
    h.geoNormal=h.shadingNormal=float3(0,1,0);
    h.roughness=1;
    if(intersection.instance==0xffffffffu)return h;
    h.hit=true;
    h.t=intersection.t;
    h.instance=intersection.instance;
    h.primitive=intersection.primitive;
    h.position=origin+dir*h.t;
    const RTInstance inst=introInstances[h.instance];
    const uint primIndex=h.primitive;
    const float2 bary=intersection.bary;
#ifdef FRONTIER_HYBRID
    h.hitBary=bary;
#endif
    h.geoNormal = introTriangleGeoNormal(inst, primIndex, dir);
    float3 shadeN;
    float2 uv;
    rtInterpolateNormalAndUV(inst, primIndex, bary, dir,
                             introVertexArena, introIndexArena, shadeN, uv);
    shadeN = materialOrientNormal(shadeN,h.geoNormal);
    h.frontFace = dot(h.geoNormal,dir)<0;
    if (!h.frontFace) h.geoNormal=-h.geoNormal;
    h.shadingNormal = h.frontFace ? shadeN : -shadeN;

    h.albedo = saturate(inst.baseColor.rgb);
#ifndef FRONTIER_SIMPLE_OPAQUE
    h.transmission = saturate(inst.emissive.w);
#endif
    h.metallic = saturate(inst.material.x);
    h.roughness = clamp(inst.material.y, 0.045, 1.0);
#ifdef FRONTIER_HYBRID
    if(inst.material.y==0)h.roughness=0;
#endif
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
    h.emissive = max(inst.emissive.rgb, float3(0.0, 0.0, 0.0)) * max(inst.material.z, 0.0);
#endif

    const uint furnaceMode = uint(max(introConst.cameraPosition.w, 0.0f) + 0.5f);
    if (furnaceMode >= 1u)
    {
        h.albedo = (furnaceMode >= 2u) ? float3(1.0f, 0.25f, 0.25f) : float3(1.0f, 1.0f, 1.0f);
        h.metallic = 0.0f;
        h.roughness = 1.0f;
        h.emissive = float3(0.0f, 0.0f, 0.0f);
        return h;
    }

    const uint texCount = materialTextureCount();
    if (introConst.sunColor.w >= 0)
    {
        const RTMaterialData mat = introMaterials[h.instance];
        RayFootprint g=textureFootprint(inst,primIndex,dir,h.t,bounce);

        const int normalTex = mat.textureIndices0.y;
        if (normalTex >= 0 && vtSlot(uint(normalTex)) < min(texCount,kRTBindlessMaterialTextureCapacity))
        {
            float2 xy=(rayTexel(normalTex,uv,g).rg*2-1)*mat.pbrFactors.z;
            float3 mapped=mappedHitNormal(inst,primIndex,bary,shadeN,xy);
            h.shadingNormal=h.frontFace ? mapped : -mapped;
        }

        const int baseTex = mat.textureIndices0.x;
        if (baseTex >= 0 && vtSlot(uint(baseTex)) < texCount && vtSlot(uint(baseTex)) < kRTBindlessMaterialTextureCapacity)
        {
            float2 baseUv=uv;
            RayFootprint baseG=g;
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
            uint tag=uint(mat.alphaAndWorkflow.z+.5);
            if(pagedBase(tag)){
                float page=introBindlessTextures[NonUniformResourceIndex(vtSlot(uint(baseTex)))]
                                .SampleLevel(introLinear,pageTableUV(tag,uv),0).a;
                baseUv=pageUV(tag,uv,page);
                baseG.mip=0;
            }
#endif
            const float3 texRgb = rayTexel(baseTex,baseUv,baseG).rgb;
            h.albedo = saturate(texRgb * mat.baseColorFactor.rgb);
        }
        else
        {
            h.albedo = saturate(mat.baseColorFactor.rgb);
        }

        const uint workflow = uint(mat.alphaAndWorkflow.z + 0.5f);
        float4 mr = 1.0f;
        const int mrTex = mat.textureIndices0.z;
        if (mrTex >= 0 && vtSlot(uint(mrTex)) < texCount && vtSlot(uint(mrTex)) < kRTBindlessMaterialTextureCapacity)
            mr = rayTexel(mrTex,uv,g);
        const float2 decoded = materialMetalRough(workflow, mat.pbrFactors.xy, mr);
        h.specGloss=(workflow&0x200000u)!=0;
        if(h.specGloss) h.specularF0=specularGlossF0(workflow,mr.rgb);
        if((workflow&0x700000u)==0x100000u){
            float3 root=(workflow&0x80000u)!=0 ?
                float3(workflow&63u,(workflow>>6)&63u,(workflow>>12)&63u)/63.f :
                float3(float(workflow&4095u)/4095.f);
            h.specularF0=lerp(root*root,h.albedo,decoded.x);
        }
        h.metallic = decoded.x;
        h.roughness = max(decoded.y, 0.045f);
#ifdef FRONTIER_HYBRID
        if(decoded.y==0)h.roughness=0;
#endif

#ifndef FRONTIER_SIMPLE_OPAQUE
        h.transmission*=layerSample(mat.layerTextures.x,uv,g).r;
        h.ior=max(1.f,mat.optical.z);
        h.thickness=mat.optical.w*layerSample(mat.layerTextures.w,uv,g).g;
        h.absorption=mat.sigma.rgb;
        h.eta=h.frontFace || h.thickness<=0 ? 1/h.ior : h.ior;
        h.coat=mat.optical.x*layerSample(mat.layerTextures.y,uv,g).r;
        h.coatRoughness=mat.optical.y*layerSample(mat.layerTextures.z,uv,g).g;
        h.coatNormal=h.frontFace ? shadeN : -shadeN;
        if(h.coat>0 && mat.textureIndices1.y>=0 && vtSlot(uint(mat.textureIndices1.y))<texCount){
            float2 xy=(rayTexel(mat.textureIndices1.y,uv,g).rg*2-1)*mat.sigma.w;
            float3 mapped=mappedHitNormal(inst,primIndex,bary,shadeN,xy);
            h.coatNormal=h.frontFace ? mapped : -mapped;
        }
#endif
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
        const int emTex = mat.textureIndices1.x;
        if (emTex >= 0 && vtSlot(uint(emTex)) < texCount && vtSlot(uint(emTex)) < kRTBindlessMaterialTextureCapacity)
        {
            h.emissive = max(rayTexel(emTex,uv,g).rgb * mat.emissiveFactor.rgb,
                             float3(0.0, 0.0, 0.0)) * max(mat.emissiveFactor.a, 0.0f);
        }
#endif
    }
    return h;
}

IntroHit introTraceClosest(float3 origin,float3 dir,uint bounce)
{
    return shadeIntersection(traceIntersection(origin,dir,bounce),origin,dir,bounce);
}

bool introTraceVisibility(float3 origin, float3 dir, float tmin, float tmax)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tmin;
    ray.TMax = tmax;
    const uint bounce=1u;
#ifdef FRONTIER_SIMPLE_OPAQUE
    static const uint queryFlags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES |
                                  RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER;
    RayQuery<queryFlags> q;
    q.TraceRayInline(introScene,queryFlags,0xFF,ray);
    q.Proceed();
#else
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> q;
    q.TraceRayInline(introScene,
        RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER, 0xFF, ray);
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            if (introAcceptAlphaTest(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(),
                                     q.CandidateTriangleBarycentrics(),dir,q.CandidateTriangleRayT(),bounce))
            {
                q.CommitNonOpaqueTriangleHit();
            }
        }
    }
#endif
    return q.CommittedStatus() == COMMITTED_NOTHING;
}

float powerWeight(float a, float b)
{
    if (a <= 0.0f) return 0.0f;
    float ratio = b / a;
    return 1.0f / (1.0f + ratio * ratio);
}

#include "frontier_transport.slang"
#include "frontier_shadow.slang"

float hitLightPdf(IntroHit h, float3 direction, uint count, float uniformProbability = 0.0f)
{
    for (uint i=0; i<count; ++i)
    {
        IntroEmissiveLight e = introEmissiveLights[i];
        if (e.meta.x != h.instance || e.meta.y == 0u) continue;
        float3 a,b,c;
        emitterTriangle(introInstances[h.instance], h.primitive, a,b,c);
        float projectedArea = 0.5f*abs(dot(cross(b-a,c-a),direction));
        if (projectedArea <= 1e-12f) return 0.0f;
        return (uniformProbability>0 ? uniformProbability : asfloat(e.meta.z))*h.t*h.t / (float(e.meta.y)*projectedArea);
    }
    return 0.0f;
}

#ifndef FRONTIER_HYBRID
float3 introGatherSample(uint2 pixel, IntroRng rng, IntroReferenceParams policy)
{
    // MGIP_REF_TERMS bit 4 isolates pixel coverage against a raster
    // center sample. Consume the same random dimensions in both modes.
    const uint termMask = uint(max(introConst.params2.z, 0.0f) + 0.5f);
    const float2 jitter = introRngNext2(rng);
    const float2 uv = (float2(pixel) + ((termMask & 16u) ? float2(.5f) : jitter)) * introConst.extentAndInv.zw;
    const float tanHalfFov = introConst.cameraForward.w;
    // tid.y = 0 is the top row of the texture on every backend; map top -> +up (cross(right, forward)).
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float3 dir = normalize(introConst.cameraForward.xyz
                                 + introConst.cameraRight.xyz * (ndc.x * tanHalfFov * introConst.cameraRight.w)
                                 + cross(introConst.cameraRight.xyz, introConst.cameraForward.xyz)
                                       * (ndc.y * tanHalfFov));
    const float3 origin = introConst.cameraPosition.xyz;

    float3 radiance = float3(0.0, 0.0, 0.0);
    float3 throughput = float3(1.0, 1.0, 1.0);
    float3 rayOrigin = origin;
    float3 rayDir = dir;
    MediumStack media=(MediumStack)0;
    float previousPdf = 0.0f;
    float skySum = 0.0f;
    const bool sampleSky = introConst.params1.w > 0.0f && introConst.cameraPosition.w < 1.0f;
    if (sampleSky)
    {
        [loop] for (uint cell=0;cell<32u;++cell) skySum += skyWeight(cell);
    }
    uint diffuseBounces = 0u;

    const bool furnaceActive = uint(max(introConst.cameraPosition.w, 0.0f) + 0.5f) >= 1u;
    // Diagnostic (MGIP_REF_TERMS): disables individual transport terms so a parity gap can be
    // attributed to a term instead of guessed. 0 = all terms on.
    const bool useSunNee = (termMask & 1u) == 0u;
    const bool useLocalLights = (termMask & 2u) == 0u;
    const bool useSunSpecular = (termMask & 4u) == 0u;
    // Diagnostic: restrict local-light NEE to the primary vertex (params3.z), used to split the reference
    // into the same primary/secondary lanes the real-time ablation reports.
    const uint localNeePrimaryOnly = uint(max(introConst.params3.z, 0.0f) + 0.5f);

    for (uint bounce = 0u; bounce < policy.maxBounces; ++bounce)
    {
        IntroHit h = introTraceClosest(rayOrigin, rayDir, bounce);
        if (!h.hit)
        {
            float skyMis = 1.0f;
            if (sampleSky && bounce>0u && previousPdf>0.0f)
                skyMis = powerWeight(previousPdf,skyPdf(rayDir,skySum));
            radiance += throughput * introEnvironmentRadiance(rayDir) * skyMis;
            break;
        }

        setInterface(h,media);
        throughput*=mediumTransmittance(media,h.t);
        if(!bounce && !h.frontFace && h.thickness>0)throughput*=exp(-h.absorption*h.t);
        const float3 V = -rayDir;
        const float3 N = h.shadingNormal;
        const float NdotV = max(dot(N, V), 1e-4f);
        const float3 F0 = furnaceActive
            ? float3(0.0f, 0.0f, 0.0f)
            : introF0(h);
        const float alpha = introAlpha(h);

        // Sun NEE with one visibility ray: full PBR (Lambertian + GGX microfacet specular)
        // matching shader.light.slang / rt_direct_light.slang.
        const float sunRadius = max(introConst.params3.x, 0.0f);
        const float3 sunDir = introSunDirection(sunRadius,rng);
        if (useSunNee && dot(N,sunDir)>0 && dot(h.geoNormal,sunDir)>0 && introConst.sunDirection.w>0)
        {
            float3 vis=analyticShadow(introOffsetRay(h.position,h.geoNormal),sunDir,1e-4f,1e4f,media);
            float3 diffuse,specular;
            introLobes(h,F0,V,sunDir,max(alpha,sunRadius),diffuse,specular);
            if(furnaceActive) diffuse=h.albedo*(1-h.metallic)*saturate(dot(N,sunDir))/kIntroPi;
            if(!useSunSpecular || furnaceActive) specular=0;
            radiance+=throughput*vis*(diffuse+specular)*introConst.sunColor.rgb*introConst.sunDirection.w;
        }

        // Sample the full local-light list by incident irradiance. A diffuse
        // albedo proxy gives zero probability to mirrors and black dielectrics.
        // The actual BSDF is evaluated once, after the visibility test.
        if (!furnaceActive && useLocalLights && (localNeePrimaryOnly == 0u || bounce == 0u))
        {
            const IntroLocalLightSample localSample = introPickLocalLight(
                introPointLights, introSpotLights,
                uint(max(introConst.params2.x, 0.0f) + 0.5f),
                uint(max(introConst.params2.y, 0.0f) + 0.5f),
                rng, h.position, N, h.geoNormal, float3(1.0f));
            if (localSample.valid)
            {
                const float3 shadowOrigin = introLocalLightShadowOrigin(
                    h.position, h.geoNormal, localSample.direction, 0.002f);
                const float3 localVis = analyticShadow(
                    shadowOrigin, localSample.direction, 1e-4f, localSample.distance, media);
                radiance += throughput * introSurfaceResponse(h,F0,V,localSample.direction,alpha)
                    * localSample.radiance * localSample.weight * localVis;
            }
        }

        float totalWeight;
        const float specProb=introSpecProbability(h,V,F0,totalWeight);

        if (sampleSky)
        {
            // A uniform component keeps support for bright details missed by the mip.
            float pickSky = introRngNext(rng);
            uint chosen = min(uint(pickSky*320.0f),31u);
            if (pickSky>=0.1f)
            {
                float ticket = (pickSky-0.1f)*skySum/0.9f;
                [loop] for (uint cell=0;cell<32u;++cell)
                {
                    ticket -= skyWeight(cell);
                    if (ticket<=0.0f) { chosen=cell; break; }
                }
            }
            float3 L = skyDirection(chosen,introRngNext2(rng));
            float nl = saturate(dot(N,L));
            if (nl>0.0f && dot(h.geoNormal,L)>0.0f &&
                introTraceVisibility(introOffsetRay(h.position,h.geoNormal),L,1e-4f,1e4f))
            {
                float p = skyPdf(L,skySum);
                float bsdf = surfacePdf(h,V,L,alpha,specProb);
                radiance += throughput*introSurfaceResponse(h,F0,V,L,alpha)*introEnvironmentRadiance(L)*(powerWeight(p,bsdf)/p);
            }
        }

        const uint emissiveCount = uint(max(introConst.params3.y, 0.0f) + 0.5f);
        if (any(h.emissive > 0.0f))
        {
            float w = 1.0f;
            if (bounce > 0u && !furnaceActive && previousPdf > 0.0f)
                w = powerWeight(previousPdf, hitLightPdf(h,rayDir,emissiveCount));
            radiance += throughput * h.emissive * w;
        }
        if (!furnaceActive && emissiveCount > 0u)
        {
            const float pick = introRngNext(rng);
            uint lo=0u, hi=emissiveCount;
            while (lo<hi)
            {
                uint mid = lo+(hi-lo)/2u;
                if (pick < asfloat(introEmissiveLights[mid].meta.w)) hi=mid;
                else lo=mid+1u;
            }
            const uint emitterIndex = min(lo,emissiveCount-1u);
            const IntroEmissiveLight emitter = introEmissiveLights[emitterIndex];
            const uint emitterInstance = emitter.meta.x;
            const uint triangleCount = emitter.meta.y;
            if (triangleCount > 0u && asfloat(emitter.meta.z) > 0.0f)
            {
                const uint tri = min(uint(introRngNext(rng) * float(triangleCount)), triangleCount - 1u);
                const RTInstance eInst = introInstances[emitterInstance];
                if ((eInst.geometry.w & 1u) != 0u)
                {
                    float3 p0,p1,p2;
                    emitterTriangle(eInst,tri,p0,p1,p2);
                    const float3 e1 = p1 - p0;
                    const float3 e2 = p2 - p0;
                    const float3 crossE = cross(e1, e2);
                    const float twiceArea = length(crossE);
                    if (twiceArea > 1e-10f)
                    {
                        // Uniform barycentric sample (sqrt warp keeps it uniform on the triangle).
                        const float ru = introRngNext(rng);
                        const float rv = introRngNext(rng);
                        const float su = sqrt(ru);
                        const float b0 = 1.0f - su;
                        const float b1 = su * (1.0f - rv);
                        const float b2 = su * rv;
                        const float3 lightPoint = p0 * b0 + p1 * b1 + p2 * b2;
                        float3 lightNormal = crossE / twiceArea;
                        const float3 toLight = lightPoint - h.position;
                        const float distSq = max(dot(toLight, toLight), 1e-6f);
                        const float dist = sqrt(distSq);
                        const float3 L = toLight / dist;
                        if (dot(lightNormal, -L) < 0.0f)
                        {
                            lightNormal = -lightNormal; // two-sided emitter
                        }
                        const float cosLight = saturate(dot(lightNormal, -L));
                        const float cosSurface = saturate(dot(N, L));
                        if (cosLight > 1e-4f && cosSurface > 0.0f && dot(h.geoNormal, L) > 0.0f)
                        {
                            const float3 shadowOrigin = introOffsetRay(h.position, h.geoNormal);
                            if (introTraceVisibility(shadowOrigin, L, 1e-4f, dist - 1e-3f))
                            {
                                const float area = 0.5f * twiceArea;
                                const float pdfArea = asfloat(emitter.meta.z) / (float(triangleCount) * area);
                                const float pdfLight = distSq * pdfArea / cosLight;
                                const float pdfBsdf = surfacePdf(h,V,L,alpha,specProb);
                                const float3 emitted=introEmitterRadiance(emitter,tri,float2(b1,b2));
                                const float3 contribution = introSurfaceResponse(h,F0,V,L,alpha) * emitted / pdfLight;
                                radiance += throughput * contribution * powerWeight(pdfLight,pdfBsdf);
                            }
                        }
                    }
                }
            }
        }

        // Continuation: furnace mode stays pure Lambertian for the exact E = pi identity;
        // normal rendering selects specular (VNDF GGX) vs diffuse (cosine) via Fresnel-weighted
        // lobe probability matching the realtime PBR material model.
        rayOrigin = introOffsetRay(h.position, h.geoNormal);
        const float2 bounceU = introRngNext2(rng);
        bool deltaEvent=false;

        if (furnaceActive)
        {
            throughput *= h.albedo;
            rayDir = introCosineHemisphere(bounceU, N);
            if (dot(rayDir, h.geoNormal) <= 0.0f)
            {
                rayDir = introCosineHemisphere(bounceU, h.geoNormal);
            }
            ++diffuseBounces;
        }
        else if (introConst.params2.w > 0.5f)
        {
            // Diagnostic only (MGIP_REF_FORCE_DIFFUSE=1): the specular lobe is skipped and the
            // throughput is the pure cosine albedo chain, i.e. exactly the transport the real-time
            // diffuse kernels trace past the primary vertex.
            float3 L = introCosineHemisphere(bounceU, N);
            if (dot(L, h.geoNormal) <= 0.0f)
            {
                L = introCosineHemisphere(bounceU, h.geoNormal);
            }
            throughput *= h.albedo * (1.0f - h.metallic);
            rayDir = L;
            ++diffuseBounces;
        }
        else
        {
            if (totalWeight <= 1e-6f) break;
            SurfaceSample event=scatterSurface(h,V,F0,specProb,bounceU,rng);
            if(!any(event.weight>0))break;
            rayDir=event.direction;
            bool crossing=crossesSurface(event.kind);
            // No NEE proposal reaches through the opposite hemisphere.
            previousPdf=crossing ? 0 : event.pdf;
            throughput*=event.weight;
            deltaEvent=event.mass>0 || crossing;
            if(crossing){
                if(!crossInterface(media,h))break;
                rayOrigin=introOffsetRay(h.position,rayDir);
            }
            if(event.kind==surfaceDiffuse)++diffuseBounces;
        }

        if (introPathFinished(bounce + 1u, diffuseBounces, policy))
        {
            // Analytic 1-vertex furnace closure (SC-003): only active when furnaceMode != 0.
            // Normal rendering must never add unoccluded sky on max-bounce termination.
            if (furnaceActive)
            {
                radiance += throughput * introEnvironmentRadiance(rayDir);
            }
            else if (deltaEvent || (previousPdf > 0.0f && (emissiveCount > 0u || sampleSky)))
            {
                // Finish the last vertex's direct-light MIS pair. This visibility ray
                // may collect emission but must never initiate another scattering event.
                const IntroHit terminal = introTraceClosest(rayOrigin,rayDir,bounce+1u);
                if(terminal.hit)throughput*=mediumTransmittance(media,terminal.t);
                if (terminal.hit && any(terminal.emissive > 0.0f))
                    radiance += throughput * terminal.emissive *
                        (deltaEvent ? 1.f : powerWeight(previousPdf,hitLightPdf(terminal,rayDir,emissiveCount)));
                else if (!terminal.hit && (sampleSky || deltaEvent))
                    radiance += throughput * introEnvironmentRadiance(rayDir) *
                        (deltaEvent ? 1.f : powerWeight(previousPdf,skyPdf(rayDir,skySum)));
            }
            break;
        }
        // Compensated roulette preserves low-energy paths in the reference mean.
        const float peak = max(throughput.r, max(throughput.g, throughput.b));
        if (peak <= 0.0f) break;
        if (!furnaceActive && bounce >= 2u)
        {
            const float survival = clamp(peak, 0.05f, 0.95f);
            if (introRngNext(rng) >= survival) break;
            throughput /= survival;
        }
    }
    return radiance;
}

#include "frontier_transport_test.slang"

[shader("compute")]
[numthreads(8, 8, 1)]
void CS_ReferencePathTrace(uint3 tid : SV_DispatchThreadID)
{
    const uint2 extent = uint2(introConst.extentAndInv.xy + 0.5);
    if (tid.x >= extent.x || tid.y >= extent.y)
    {
        return;
    }

    if (introConst.params1.y < 0.0f)
    {
        const uint mode = uint(-introConst.params1.y);
        if(mode==9u) {
            introAccum[tid.xy]=float4(checkSurfaceDistribution(tid.xy),1);
            return;
        }
        const float2 uv = (float2(tid.xy)+0.5f)*introConst.extentAndInv.zw;
        const float2 ndc = float2(uv.x*2-1,1-uv.y*2);
        const float3 forward = introConst.cameraForward.xyz;
        const float3 right = introConst.cameraRight.xyz;
        const float3 dir = normalize(forward + introConst.cameraForward.w *
            (right * (ndc.x*introConst.cameraRight.w) + cross(right,forward)*ndc.y));
        if(mode>=12u){
            introAccum[tid.xy]=float4(checkMediumPath(tid.xy,mode,dir),1);
            return;
        }
        const IntroHit h = introTraceClosest(introConst.cameraPosition.xyz,dir,0u);
        float3 value = 0.0f;
        if (h.hit)
        {
            if (mode == 1u) value = h.albedo;
            if (mode == 2u) value = h.shadingNormal*0.5f + 0.5f;
            if (mode == 3u) value = min(h.t*dot(dir,forward),65504.0f);
            if (mode == 4u) value = h.roughness;
            if (mode == 5u) value = h.metallic;
            if (mode == 6u) value = h.emissive;
            if (mode == 7u) value = h.transmission;
            if (mode == 8u) value = introF0(h);
            if (mode == 10u) value = float3(h.coat,h.coatRoughness,h.thickness);
            if (mode == 11u) value = float3(h.ior,h.absorption.r,h.coatNormal.x);
        }
        introAccum[tid.xy] = float4(value,1.0f);
        return;
    }

    IntroReferenceParams policy;
    policy.accumulatedSamples = uint(introConst.params0.x + 0.5);
    policy.maxBounces = uint(max(introConst.params0.y, 1.0));
    policy.maxDiffuseBounces = uint(max(introConst.params0.z, 1.0));
    policy.fireflyClampThreshold = introConst.params1.x;
    policy.restartedThisFrame = uint(introConst.params0.w + 0.5);

    // Gather a block of samples in fp32 registers and merge once. The accumulator target is
    // rgba16Sfloat: merging a single sample with weight 1/(n+1) stops being representable once n reaches
    // a few thousand, which silently froze/drifted the "converged" reference (see
    // render/rt/intro/ReferencePathTracer.h, kReferenceSamplesPerDispatch). With a block merge the weight
    // is N/(n+N), N times larger, so the same target stays accurate for the sample counts this pipeline
    // compares against.
    const uint blockSize = max(uint(introConst.params1.y + 0.5f), 1u);
    float3 blockSum = float3(0.0f, 0.0f, 0.0f);
    for (uint k = 0u; k < blockSize; ++k)
    {
        IntroReferenceParams samplePolicy = policy;
        samplePolicy.accumulatedSamples = policy.accumulatedSamples + k;
        IntroRng rng;
        introRngInit(rng, tid.xy, samplePolicy.accumulatedSamples, uint(introConst.params3.w));
        blockSum += introClampFirefly(introGatherSample(tid.xy, rng, samplePolicy),
                                      samplePolicy.fireflyClampThreshold);
    }
    const float3 blockMean = blockSum * (1.0f / float(blockSize));
    const float3 previous = introAccum[tid.xy].rgb;
    float3 merged;
    if (policy.restartedThisFrame != 0u || policy.accumulatedSamples == 0u)
    {
        merged = blockMean;
    }
    else
    {
        const float w = float(blockSize) / float(policy.accumulatedSamples + blockSize);
        merged = lerp(previous, blockMean, w);
    }
    introAccum[tid.xy] = float4(max(merged, float3(0.0f, 0.0f, 0.0f)), 1.0);
}

#endif // FRONTIER_HYBRID
