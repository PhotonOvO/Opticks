#ifndef MGIP_MATERIAL_SURFACE
#define MGIP_MATERIAL_SURFACE

// Both paths supply linear samples. White is the neutral missing texture.
// Keep geometric AA and the BSDF roughness floor outside material decoding.
float2 materialMetalRough(uint workflow, float2 factors, float4 texel)
{
    if (workflow == 1u)
        return float2(0.0f, saturate(1.0f - factors.y * texel.a));
    return saturate(factors * texel.bg);
}

bool materialAlphaPass(float alpha, float cutoff)
{
    return alpha >= cutoff;
}
#endif
