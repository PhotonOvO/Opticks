#ifndef MGIP_MATERIAL_SURFACE
#define MGIP_MATERIAL_SURFACE

// Both paths supply linear samples. White is the neutral missing texture.
// Keep geometric AA and the BSDF roughness floor outside material decoding.
float2 materialMetalRough(uint workflow, float2 factors, float4 texel)
{
    if (workflow != 0u)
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
#ifdef DEMO_D3D12
    if(workflow>=0x200000u && transmission==0){
        uint3 q=uint3(round(sqrt(specularGlossF0(workflow,texel))*float3(31,31,15)));
        return -f16tof32(1024u+q.r+(q.g<<5)+(q.b<<10));
    }
#endif
    return transmission;
}

bool materialAlphaPass(float alpha, float cutoff)
{
    return alpha >= cutoff;
}
#endif
