#include "grass_lane.h"

// One lane per blade. Each 25 cm cell contributes 64, 16 or 6 lanes.
// No triangle expansion or alpha-cutout cards. Reverse-Z and attributes are
// published together so a losing blade cannot overwrite a nearer one's color.
struct GrassCamera
{
    float4x4 vp, invVP, stableVP, previousVP;
    float4 eyeRange, size, wind, previousEye;
    float4 distances;
    uint4 work;
};
[[vk::binding(0,0)]] ConstantBuffer<GrassCamera> g;
[[vk::binding(1,0)]] StructuredBuffer<float4> roots;
[[vk::binding(2,0)]] RWStructuredBuffer<uint> hits;

[shader("compute")]
[numthreads(128,1,1)]
void grassClear(uint3 id : SV_DispatchThreadID)
{
#ifdef MGIP_GRASS_BLOCKS
    uint pitch = grassBlockPitch(uint(g.size.x));
    uint index = id.x + grassBlockFirstRow(uint(g.wind.w)) * pitch;
    if (index < pitch * grassBlockRows(uint(g.size.y))) hits[index] = 0;
#else
    uint index = id.x + uint(g.wind.w)*uint(g.size.x);
    if (index < uint(g.size.x)*uint(g.size.y)) hits[index] = 0;
#endif
}

uint mixSeed(uint a)
{
    a ^= a >> 16;
    a *= 0x7feb352du;
    a ^= a >> 15;
    a *= 0x846ca68bu;
    return a ^ (a >> 16);
}

float2 randomPair(uint bits)
{
    return float2(bits & 65535u, bits >> 16) * (1.0 / 65536.0);
}

float breeze(float2 xz, float t)
{
    return .024 * sin(dot(xz,float2(1.9, .72)) + t*1.65)
         + .011 * sin(dot(xz,float2(-.6, 3.7)) + t*2.6);
}

float growth(float d, uint tier, float range)
{
    float2 band = tier == 0u ? g.distances.xy :
                  tier == 1u ? g.distances.yz : float2(g.distances.w, range);
    return 1. - smoothstep(band.x, band.y, d);
}

[shader("compute")]
[numthreads(64,1,1)]
void grassBlades(uint3 id : SV_DispatchThreadID)
{
    uint task = id.x;
    if (task >= g.work.z) return;
    GrassLane blade = decodeGrassLane(task,g.work.x,g.work.y,g.work.w);
    uint index = blade.index;
    float4 root = roots[blade.cell];
    uint seed = mixSeed(asuint(root.x) ^ (asuint(root.z) * 1664525u));
    // The first four samples cover the quadrants, the first 16 a 4x4 grid.
    // Never re-seed a surviving blade when the camera crosses a tier.
    uint x = ((index & 1u)<<2) | ((index & 4u)>>1) | ((index & 16u)>>4);
    uint y = ((index & 2u)<<1) | ((index & 8u)>>2) | ((index & 32u)>>5);
    uint lane = (x | (y<<3)) ^ (seed & 63u);
    uint tier = grassBladeTier(index);
    uint bits = mixSeed(seed + lane * 0x9e3779b9u);
    float2 r = randomPair(bits);
    float2 s = randomPair(mixSeed(bits));
    float2 q = randomPair(mixSeed(bits + 113u));
    float distanceToEye = length(root.xz-g.eyeRange.xz);
    float fade = growth(distanceToEye, tier, g.eyeRange.w);
    float height = root.w * (.65 + .67*s.y) * fade;
    if (height < .003) return;
    // Stratification avoids a dense central spike and empty corners between cells.
    float2 offset = (float2(lane & 7u, lane >> 3) + r) * (.34/8.) - .17;
    float3 base = root.xyz + float3(offset.x, -.008, offset.y);
    float2 lean = (q-.5) * (.76*height) + offset * (.32*fade);
    lean.x += breeze(base.xz,g.wind.x) * fade;
    float4 a = mul(g.vp,float4(base,1));
    float4 b = mul(g.vp,float4(base + float3(lean.x,height,lean.y),1));
    if (min(a.w,b.w) < .1) return;
    float3 start = a.xyz/a.w, end = b.xyz/b.w;
    float2 p0 = (start.xy*.5+.5)*g.size.xy;
    float2 p1 = (end.xy*.5+.5)*g.size.xy;
    if (any(max(p0,p1) < -16.) || any(min(p0,p1) > g.size.xy + 16.)) return;
    // Scan-convert the quadratic centreline along its major screen axis.
    float2 v = p1-p0;
    bool sideways = abs(v.x)>abs(v.y);
    float2 major = sideways ? float2(p0.x, p1.x) : float2(p0.y, p1.y);
    if (abs(major.y - major.x) < .7) return;
    int lo = max(sideways ? 0 : int(g.wind.w), int(ceil(min(major.x, major.y) - .5)));
    int hi = min(int(sideways ? g.size.x : g.size.y), int(ceil(max(major.x, major.y) - .5)));
    if (lo >= hi) return;
    // Reuse both endpoints and the projection of world up for the bend.
    float4 c = lerp(a,b,.18) + (.44*height)*mul(g.vp,float4(0,1,0,0));
    float2 bend = (c.xy/c.w*.5+.5)*g.size.xy - .5*(p0+p1);
    if (sideways) { p0=p0.yx; p1=p1.yx; v=v.yx; bend=bend.yx; }
    float slope = v.x/v.y;
    float curve = clamp(bend.x - slope*bend.y,-12.,12.);
    float invMajor = rcp(v.y);
    float minWidth = .64 + .18*smoothstep(7.,13.,distanceToEye);
    float width = clamp((.0036+.003*s.x)*g.size.y/a.w, minWidth, 3.5);
    float patch = sin(dot(base.xz,float2(.74,1.91)) + .78*sin(base.z*3.5-base.x*1.6));
#ifdef MGIP_MOBILE_FP16
    half tone = (half(.84)+half(.25)*half(r.x)) * (half(.94)+half(.12/255.)*half(seed&255u));
#else
    float tone = (.84+.25*r.x) * (.94+.12*float(seed&255u)/255.);
#endif
    uint tint = uint(clamp(3.5+2.*patch+(s.x-.5)*5.9,0.,7.));
    uint variation = tint | (((bits >> 27) & 3u) << 3) | (tier << 5);
#ifdef MGIP_GRASS_BLOCKS
    // j is already clipped to the major axis. The scissor limits y on
    // the minor axis only when the blade is horizontal.
    const int low = sideways ? int(g.wind.w) : 0;
    const int high = int(sideways ? g.size.y : g.size.x);
    const uint pitch = grassBlockPitch(uint(g.size.x));
#endif
    for (int j=lo; j<hi; ++j)
    {
        float t = saturate((float(j)+.5-p0.y)*invMajor);
        float centre = p0.x + t*(v.x + (2.*curve)*(1.-t));
        float halfWidth = max(.28, width * (1.0-t*t));
        // Thin tips still hit their nearest pixel. Integrate the projected
        // blade width over that pixel instead of flashing a full-bright tip.
        float support = max(.5,halfWidth);
        int first = int(ceil(centre-support-.5));
        int last = int(ceil(centre+support-.5))-1;
        // Positive reverse Z in the nearby grass volume lies in [2^-15,1].
        // Retain four exponent bits and twelve mantissa bits using 32-bit ops.
        uint depth = (asuint(lerp(start.z,end.z,t)) - 0x38000000u + 1024u) >> 11;
        uint packed = (depth << 16) | (variation << 4) | uint(round(t*t*fade*15.));
#ifdef MGIP_MOBILE_FP16
        half tipCoverage = half(saturate((1.-t)*abs(v.y)+.5));
        half brightness = (half(.35)+half(.81)*half(t))*tone;
#else
        float tipCoverage = saturate((1.-t)*abs(v.y)+.5);
        float brightness = (.35+.81*t)*tone;
#endif
#ifdef MGIP_GRASS_BLOCKS
        first = max(first, low);
        last = min(last, high - 1);
#endif
        for (int i=first; i<=last; ++i)
        {
            uint2 pixel = sideways ? uint2(j,i) : uint2(i,j);
#ifndef MGIP_GRASS_BLOCKS
            if (pixel.y >= uint(g.wind.w) && all(pixel < uint2(g.size.xy)))
#endif
            {
                float coverage = saturate(min(2.*halfWidth,halfWidth+.5-abs(float(i)+.5-centre)));
                // Approximate the shaded canopy behind a fractional blade.
#ifdef MGIP_MOBILE_FP16
                // Edge tests, coverage, depth and visibility stay in FP32.
                half filtered = lerp(half(.75), brightness, half(coverage)*tipCoverage);
                uint shade = uint(clamp(filtered*half(25.5)+half(.25), half(1), half(31)));
#else
                float filtered = lerp(.75, brightness, coverage*tipCoverage);
                uint shade = uint(clamp(filtered*25.5+.25,1.,31.));
#endif
#ifdef MGIP_GRASS_BLOCKS
                InterlockedMax(hits[grassBlockIndex(pixel.x,pixel.y,pitch)],packed | (shade<<11));
#else
                InterlockedMax(hits[pixel.y*uint(g.size.x)+pixel.x],packed | (shade<<11));
#endif
            }
        }
    }
}

[shader("vertex")]
float4 grassScreen(uint id : SV_VertexID) : SV_Position
{
    return float4(float2((id<<1)&2u,id&2u)*2.-1.,0.,1.);
}

struct Surface
{
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
    float4 emission : SV_Target2;
    float2 velocity : SV_Target3;
    float depth : SV_Depth;
};

float2 grassOct(float tilt)
{
    float3 n = float3(tilt*.68, 1., .076 - tilt*.53);
    return 1.0 - n.yx / dot(abs(n), float3(1.0));
}

[shader("fragment")]
Surface grassSurface(float4 position : SV_Position)
{
    uint2 pixel = uint2(position.xy);
#ifdef MGIP_GRASS_BLOCKS
    uint h = hits[grassBlockIndex(pixel.x,pixel.y,grassBlockPitch(uint(g.size.x)))];
#else
    uint h = hits[pixel.y*uint(g.size.x)+pixel.x];
#endif
    if (h == 0u) discard;
    uint tier = (h >> 9) & 3u;
#ifdef MGIP_MOBILE_FP16
    // Only the packed blade color uses half. Keep the normal and
    // subsequent world-space reconstruction in float.
    half light = half((h >> 11) & 31u) * half(1.0 / 25.5);
    half dry = half((h >> 4) & 7u) * half(1.0 / 7.0);
    half3 leaf = lerp(half3(float3(.047,.111,.025)), half3(float3(.19,.196,.059)), dry*dry);
#else
    float light = float((h>>11)&31u)/25.5;
    float dry = float((h>>4)&7u)/7.;
    float3 leaf = lerp(float3(.047,.111,.025),float3(.19,.196,.059),dry*dry);
#endif
    // Two tilt bits select four normals. Only the sign of x differs
    // within a symmetric pair. Both z values use the lower oct hemisphere.
    uint code = (h >> 7) & 3u;
    float2 oct = (code == 0u || code == 3u) ? grassOct(.5) : grassOct(1.0/6.0);
    if (code < 2u) oct.x = -oct.x;
    Surface o;
    // Reserved roughness code. Tile lighting restores .86 and forwards the
    // coverage tag only for blades that survived the scene depth test.
    o.albedo = float4(leaf*light*light,0.);
#ifdef MGIP_MOBILE_FP16
    o.normal = float4(oct*.5+.5,0.,saturate(half(.58)+half(.54)*light));
#else
    o.normal = float4(oct*.5+.5,0.,saturate(.58+.54*light));
#endif
    o.emission = float4(0.);
    o.depth = asfloat(((h >> 16) << 11) + 0x38000000u);
    float4 p = mul(g.invVP,float4(position.xy*g.size.zw*2.-1.,o.depth,1.));
    p /= p.w;
    float4 current = mul(g.stableVP,p);
    float tip = float(h & 15u)/15.;
    float fade = growth(length(p.xz-g.eyeRange.xz),tier,g.eyeRange.w);
    float prevFade = growth(length(p.xz-g.previousEye.xz),tier,g.wind.z);
    float progress = saturate(tip/max(fade,.025));
    p.y += .17*sqrt(progress)*(prevFade-fade);
    p.x += progress*(prevFade*breeze(p.xz,g.wind.x-g.wind.y)-fade*breeze(p.xz,g.wind.x));
    float4 previous = mul(g.previousVP,p);
    o.velocity = previous.w > .00001 ? clamp(.5*(current.xy/current.w - previous.xy/previous.w),-2.,2.) : float2(2.);
    return o;
}
