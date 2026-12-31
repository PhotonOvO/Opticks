#include "shader_io.h"

[[vk::binding(0, 0)]]
Texture2D<float> depthTexture;
[[vk::binding(1, 0)]]
Texture2D<float4> normalMaterialTexture;
[[vk::binding(2, 0)]]
RWTexture2D<float> aoRaw;

[[vk::push_constant]]
ConstantBuffer<AOPushConstants> aoPush;

float3 decodeNormalOct(float2 encoded)
{
    float2 f = encoded * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    if(n.z < 0.0)
    {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return normalize(n);
}

float loadDepth(uint2 coord, uint2 size)
{
    return depthTexture.Load(int3(min(coord, size - uint2(1u, 1u)), 0));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void kernelGTAO(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 outputSize = uint2(aoPush.params0.xy);
    if(dispatchThreadId.x >= outputSize.x || dispatchThreadId.y >= outputSize.y)
    {
        return;
    }

    const uint2 inputSize = max(outputSize * 2u, uint2(1u, 1u));
    const uint2 fullCoord = min(dispatchThreadId.xy * 2u + uint2(1u, 1u), inputSize - uint2(1u, 1u));
    const float centerDepth = loadDepth(fullCoord, inputSize);
    if(centerDepth <= 0.0001)
    {
        aoRaw[dispatchThreadId.xy] = 1.0;
        return;
    }

#ifdef MGIP_TILE_DEFERRED
    // Integrate the horizon on both sides of two rotated slices. Perspective
    // ratios cancel the near plane for the reversed-Z depth projection.
    uint width, height;
    depthTexture.GetDimensions(width, height);
    int2 edge = int2(width, height) - 1;
    int2 p = min(int2(fullCoord), edge);
    float dx = depthTexture.Load(int3(min(p + int2(1,0), edge), 0))
             - depthTexture.Load(int3(max(p - int2(1,0), 0), 0));
    float dy = depthTexture.Load(int3(min(p + int2(0,1), edge), 0))
             - depthTexture.Load(int3(max(p - int2(0,1), 0), 0));
    const float2 axes[4] = {float2(1,0), float2(0.92387953,0.38268343),
                            float2(0.70710678,0.70710678), float2(0.38268343,0.92387953)};
    float2 axis = axes[(p.x/2 + 2*(p.y/2)) & 3];
    float visible = 0.0;
    [unroll] for(int slice=0; slice<2; ++slice)
    {
        float slope = clamp(dot(float2(dx,dy),axis)*0.5*height/max(centerDepth,1e-5), -1.0, 1.0);
#ifdef MGIP_MOBILE_FP16
        // For n = atan(slope), sin(n) = slope * cos(n).
        float cosN = rsqrt(1.0 + slope*slope);
#else
        float n = atan(slope);
#endif
        [unroll] for(int signIndex=0; signIndex<2; ++signIndex)
        {
            float side = signIndex == 0 ? -1.0 : 1.0;
#ifdef MGIP_MOBILE_FP16
            half horizon = half(0);
#else
            float horizon = 0.0;
#endif
            [unroll] for(int step=1; step<=3; ++step)
            {
                float r = max(1.0,aoPush.params0.z*float(step*step)/9.0);
                int2 q = clamp(p + int2(round(axis*side*r)), 0, edge);
                float z = depthTexture.Load(int3(q,0));
                float dz = 1.0 - centerDepth/max(z,1e-5);
                float lateral = r / float(height);
                float h = dz*rsqrt(dz*dz+lateral*lateral);
#ifdef MGIP_MOBILE_FP16
                // Compute the depth ratio, small squared lengths and
                // normalization in FP32 before reducing bounded weights.
                half attenuation = half(saturate(1.0 - abs(dz)*4.0));
                horizon = max(horizon, half(h) * attenuation);
#else
                horizon = max(horizon, h*saturate(1.0-abs(dz)*4.0));
#endif
            }
#ifdef MGIP_MOBILE_FP16
            // cos(min(acos(h), pi/2 + n)) = max(h, -sin(n)).
            // Expand cos(2*limit - n) to avoid three trig calls per side.
            float sinN = slope * cosN * side;
            float cosLimit = max(saturate(float(horizon)), -sinN);
            float sinLimit = sqrt(saturate(1.0 - cosLimit*cosLimit));
            visible += .5 * (sinLimit * (sinLimit*cosN - cosLimit*sinN)
                           + acos(cosLimit)*sinN);
#else
            float normalAngle = n*side;
            float limit = min(acos(saturate(float(horizon))), 1.5707963+normalAngle);
            visible += (cos(normalAngle) + 2.0*limit*sin(normalAngle)
                      - cos(2.0*limit-normalAngle))*0.25;
#endif
        }
        axis = float2(-axis.y,axis.x);
    }
    aoRaw[dispatchThreadId.xy] = saturate(1.0 - (1.0-visible*0.5)*aoPush.params0.w);
#else
    const float3 normal = decodeNormalOct(normalMaterialTexture.Load(int3(fullCoord, 0)).rg);
    const float radius = max(aoPush.params0.z, 1.0);
    const float intensity = max(aoPush.params0.w, 0.0);
    const int2 dirs[4] = { int2(1, 0), int2(0, 1), int2(1, 1), int2(-1, 1) };
    float occlusion = 0.0;
    float weightSum = 0.0;

    [unroll]
    for(uint d = 0u; d < 4u; ++d)
    {
        [unroll]
        for(uint s = 1u; s <= 5u; ++s)
        {
            const int2 offset = dirs[d] * int(round(float(s) * radius / 5.0));
            const uint2 sampleCoord = uint2(clamp(int2(fullCoord) + offset, int2(0, 0), int2(inputSize) - int2(1, 1)));
            const float sampleDepth = loadDepth(sampleCoord, inputSize);
            const float depthDelta = sampleDepth - centerDepth; // reversed-Z: larger depth = closer; positive delta means sample is closer than center
            const float rangeWeight = saturate(1.0 - abs(depthDelta) * aoPush.params1.z);
            const float normalWeight = saturate(abs(normal.z) * aoPush.params1.w + (1.0 - aoPush.params1.w));
            const float hit = depthDelta > 0.0008 ? 1.0 : 0.0;
            const float weight = rangeWeight * normalWeight / float(s);
            occlusion += hit * weight;
            weightSum += weight;
        }
    }

    const float ao = saturate(1.0 - intensity * occlusion / max(weightSum, 0.0001));
    aoRaw[dispatchThreadId.xy] = ao;
#endif
}
