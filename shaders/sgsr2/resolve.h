// Copyright (c) 2024, Qualcomm Innovation Center, Inc. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause
// See LICENSE. Slang port of snapdragon-gsr/sgsr/v2/include/glsl_2_pass_fs
// at d926f074bcb9d714e179f1ce0fcb9ee2eeb5074e. Fuse convert and upscale:
// the GBuffer already provides unjittered current-minus-previous UV motion.
// All color and history remain linear HDR. No exposure ratio is required.

float sgsrMax4(float4 d) { return max(max(d.x,d.y), max(d.z,d.w)); }

float3 sgsrConvert(float2 center, float2 texel)
{
    float2 uv = center - 0.5 * texel;
    float4 a = getBindlessTexture(kGBufferDepthIndex).GatherRed(uv);
    float4 b = getBindlessTexture(kGBufferDepthIndex).GatherRed(uv + float2(2*texel.x,0));
    float4 c = getBindlessTexture(kGBufferDepthIndex).GatherRed(uv + float2(0,2*texel.y));
    float4 d = getBindlessTexture(kGBufferDepthIndex).GatherRed(uv + 2*texel);
    // Reverse Z: max of the four inner taps is the nearest receiver.
    float nearest = max(max(a.z,b.w),max(c.y,d.x));
    float4 nearTaps = float4(sgsrMax4(a),sgsrMax4(b),sgsrMax4(c),sgsrMax4(d));
    float tanHalfFovX = rcp(max(abs(camera.projection[0][0]), 1e-5));
    float sep = 1.37e-5 * tanHalfFovX * length(rcp(texel)) * nearest;
    float4 overlap = saturate(sep / (abs(nearest - nearTaps) + 1.19e-7));
    float depthClip = nearest > 1e-5 ? saturate(1.0 - dot(overlap, float4(0.25))) : 0.0;
    float2 velocity = getBindlessTexture(kVelocityIndex).SampleLevel(center, 0).xy;
    return float3(velocity, depthClip);
}

float sgsrFastLanczos(float base)
{
    float y = base - 1.0;
    float y2 = y*y;
    return (0.75*y + y2)*y2;
}

float4 sgsrResolve(float2 uv)
{
    float2 texel = postProcess.params1.xy;
    float2 size = rcp(texel);
    // Opticks shifts the raster pixel by minus the projection jitter.
    float2 jitter = -postProcess.params2.xy;
    float2 src = uv * size + jitter;
    float2 pos = clamp(floor(src), 0.0, size-1.0) + 0.5;
    float3 mda = sgsrConvert(pos*texel, texel);
    float2 prevUv = uv - mda.xy;
    float4 history = getBindlessTexture(kSceneColorHistoryReadIndex).SampleLevel(saturate(prevUv),0);
    float motion = length(2.0 * mda.xy / postProcess.params1.zw);
    float depthClip = mda.z;
    float kernelMax = postProcess.params0.x;
    float kernelMin = max(1.0, 0.3 + 0.3 * kernelMax);
    float kernel = 0.5 * lerp(kernelMax, kernelMin, 0.25 * depthClip);
    float curve = lerp(-2.0,-3.0,saturate(motion*0.02));

    // Five-tap FS variant. Match texelFetch at the input resolution and
    // clamp explicitly at the viewport rim, including on odd-sized targets.
    const float2 offsets[5] = {float2(0,0),float2(0,1),float2(1,0),float2(-1,0),float2(0,-1)};
    float4 sum = 0;
    float4 canopy = 0;
    float grassCenter = 0;
    // RGB taps come from RGBA16F. Reduce bounds in their storage
    // precision. Keep HDR samples, weights and moments in float.
#ifdef MGIP_MOBILE_FP16
    typedef half3 Bound;
#else
    typedef float3 Bound;
#endif
    float3 mean = 0, second = 0;
    Bound lower = Bound(65504.0), upper = Bound(0);
    float boxWeight = 0, shadow = 1;
    [unroll] for(int i=0; i<5; ++i)
    {
        float2 p = pos + offsets[i];
        float4 tap = getBindlessTexture(kSceneColorHdrIndex).SampleLevel(clamp(p,0.5,size-0.5)*texel,0);
        float grass = step(1.5,tap.a);
        if (i == 0)
        {
            grassCenter = grass;
            shadow = saturate(tap.a - 2.0*grass);
        }
        // Reuse the five lighting samples. Only covered blades contribute
        // to the canopy average, never adjacent actors or paving.
        canopy += float4(tap.rgb,1.0) * grass * (i == 0 ? 2.0 : 1.0);
        float2 v = p-src;
        float r2 = dot(v,v);
        float w = sgsrFastLanczos(saturate(r2*kernel*kernel));
        sum += float4(tap.rgb,1.0)*w;
        float bw = exp(r2*curve);
        lower = min(lower,Bound(tap.rgb));
        upper = max(upper,Bound(tap.rgb));
        mean += tap.rgb*bw;
        second += tap.rgb*tap.rgb*bw;
        boxWeight += bw;
    }
    float3 lo = float3(lower), hi = float3(upper);
    mean /= boxWeight;
    float3 sigma = sqrt(abs(second/boxWeight - mean*mean));
    float3 current = clamp(sum.rgb/max(sum.a,1e-6), max(0.0,lo-0.075), hi+0.075);
    float interior = grassCenter * saturate((canopy.a-2.0)*0.25);
    float3 filteredGrass = canopy.rgb / max(canopy.a,1.0);
    current = lerp(current,filteredGrass,.55*interior);
    float weight = sum.a / 3.0;
    float update = 1.0-depthClip;
    update = min(update,lerp(update,weight*10.0,saturate(motion*10.0)));
    update = min(update,lerp(update,weight,saturate(motion*0.05)));
    float boxScale = max(depthClip,saturate(motion*0.05));
    float3 spread = sigma * lerp(postProcess.params0.y,1.0,boxScale);
    // Blade-to-blade depth changes inside the canopy are poor evidence of
    // disocclusion. Stabilize the clip box but stay within the current taps.
    mean = lerp(mean,filteredGrass,.6*interior);
    spread *= 1.0 + .4*interior;
    lo = max(lo,mean-spread);
    hi = min(hi,mean+spread);
    float contribution = (any(history.rgb < lo) || any(history.rgb > hi))
        ? (dot(abs(mda.xy),float2(2.0)) > 1e-6 ? 0.0 : postProcess.params0.z) : 1.0;
    float3 past = lerp(clamp(history.rgb,lo,hi),history.rgb,contribution);
    update = lerp(min(update,0.1), update, contribution);
    float alpha = saturate(weight/max(1.192e-7,update+weight));
    alpha = lerp(alpha,min(alpha,.20 + .18*depthClip),interior);
    // History invalidation is handled by the caller. Reject offscreen history
    // and changing shadow visibility, which object velocity cannot transport.
    if (any(prevUv < 0.0) || any(prevUv > 1.0)) alpha = 1.0;
    if (history.a >= 0.0)
        alpha = max(alpha,smoothstep(0.01,0.05,abs(shadow-history.a)));
    return float4(max(0.0,lerp(past,current,alpha)),shadow);
}
