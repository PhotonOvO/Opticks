#ifndef MGIP_MATERIAL_SURFACE
#define MGIP_MATERIAL_SURFACE

// Opaque metallic-roughness base maps may use a software page table.
// Slot 0 stores the table in alpha (linear for both sRGB and UNORM).
// A zero entry selects the always-resident coarse image at the bottom right.
bool pagedBase(uint tag){return (tag & 0x400000u)!=0;}
float2 pageTableUV(uint tag,float2 uv){
    float grid=float((tag>>8)&255u);
    return (floor(frac(uv)*grid)+.5)/(66.*float(tag&255u));
}
float2 pageUV(uint tag,float2 uv,float entry){
    uint slot=uint(entry*255+.5);
    uint side=tag&255u;
    float extent=66.*float(side);
    float grid=float((tag>>8)&255u);
    if(!slot){
        float tail=float(side-1u)*66.;
        return (extent-tail+1.+frac(uv)*(tail-2.))/extent;
    }
    return (float2(slot%side,slot/side)*66.+1.+frac(uv*grid)*64.)/extent;
}

// Both paths supply linear samples. White is the neutral missing texture.
// Keep geometric AA and the BSDF roughness floor outside material decoding.
float2 materialMetalRough(uint workflow, float2 factors, float4 texel)
{
    if (workflow != 0u && !pagedBase(workflow))
        return float2(0.0f, saturate(1.0f - factors.y * texel.a));
    return saturate(factors * texel.bg);
}

float3 specularGlossF0(uint workflow,float3 texel)
{
    float3 factor=float3(workflow&127u,(workflow>>7)&127u,(workflow>>14)&127u)/127.0;
    return saturate(texel*factor*factor);
}

// SG and thin transmission use disjoint shading models. Negative, finite
// binary16 values carry 5:5:4 sqrt-encoded F0 without another MRT.
float surfaceAux(uint workflow,float3 texel,float transmission)
{
#if defined(DEMO_D3D12) || defined(DEMO_METAL)
    if((workflow&0x200000u)!=0 && transmission==0){
        uint3 q=uint3(round(sqrt(specularGlossF0(workflow,texel))*float3(31,31,15)));
        return -f16tof32(1024u+q.r+(q.g<<5)+(q.b<<10));
    }
#endif
    return transmission;
}

// Both GBuffer and VB2 use perceptual roughness. Filter the squared
// GGX alpha, then convert back to perceptual units for storage.
float materialFilteredRoughness(float perceptual, float3 du, float3 dv)
{
    float alpha = perceptual * perceptual;
    float kernel = min(0.5 * (dot(du, du) + dot(dv, dv)), 0.4);
    return sqrt(sqrt(saturate(alpha * alpha + kernel)));
}

bool materialAlphaPass(float alpha, float cutoff)
{
    return alpha >= cutoff;
}
#endif
