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

bool twoSided(uint workflow) { return (workflow & 0x800000u) != 0; }

// A reflected instance reverses winding and tangent handedness. The cofactor
// is det(M) M^-T, so the normalized normal needs only the determinant sign.
float3x3 materialCofactor(float3x3 m)
{
    return float3x3(cross(m[1],m[2]),cross(m[2],m[0]),cross(m[0],m[1]));
}
float orientation(float3x3 m) { return dot(m[0],cross(m[1],m[2]))<0 ? -1.f : 1.f; }
float3 unitOrZero(float3 v) { return v*rsqrt(max(dot(v,v),1e-30f)); }
// Dynamic vertices keep the full previous position in xyz. The sign and
// exponent of w distinguish the 23-bit tangent from ordinary +/-1 and
// the original -4 marker (previous position without a usable tangent).
bool hasPreviousPosition(float w) { return w == -4.f || w <= -8.f; }
float4 materialTangent(float4 aux)
{
    if(aux.w > -8.f) return aux.w == -4.f ? float4(0) : aux;
    uint bits=asuint(aux.w);
    float2 xy=(float2(bits&2047u,(bits>>11)&2047u)-1023.f)/1023.f;
    float3 t=float3(xy,1-abs(xy.x)-abs(xy.y));
    if(t.z<0)t.xy=(1-abs(xy.yx))*float2(xy.x<0?-1:1,xy.y<0?-1:1);
    return float4(unitOrZero(t),(bits&0x400000u)!=0?-1.f:1.f);
}
// Align the interpolated frame to the original triangle before applying
// the normal map. A camera-facing test would flip smooth silhouettes.
float3 materialOrientNormal(float3 n, float3 face)
{
    return dot(n,face)<0.f ? -n : n;
}
float3 materialMappedNormal(float3 n, float4 tangent, float2 xy)
{
    float xy2 = dot(xy,xy);
    if (xy2 > .85f) xy *= rsqrt(xy2/.85f);
    float3 t = tangent.xyz-n*dot(n,tangent.xyz);
    if (dot(t,t)<1.e-6f || abs(tangent.w)<1.e-6f) return n;
    t = normalize(t);
    return normalize(t*xy.x+cross(n,t)*(tangent.w<0?-xy.y:xy.y)+n*sqrt(max(0.f,1-dot(xy,xy))));
}
float materialFilteredRoughness(float r, float3 du, float3 dv)
{
    float a=r*r;
    return sqrt(sqrt(saturate(a*a + min(.5*(dot(du,du)+dot(dv,dv)),.4))));
}

// Both paths supply linear samples. White is the neutral missing texture.
// Keep geometric AA and the BSDF roughness floor outside material decoding.
float2 materialMetalRough(uint workflow, float2 factors, float4 texel)
{
    if (((workflow & 0x200000u) != 0u || (workflow & 0x7fffffu)==1u) && !pagedBase(workflow))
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
    // Reserved outside the SG binary16 range. Only layered surfaces require
    // recovering UV/medium identity from the nearest ray hit in HybridRT.
    if((workflow&0x1000000u)!=0)return -8.f;
    if((workflow&0x700000u)==0x100000u)
        return -f16tof32(0x5c00u+(workflow&4095u));
    if((workflow&0x200000u)!=0 && transmission==0){
        float3 root=sqrt(specularGlossF0(workflow,texel));
        // Neutral reflectance must remain neutral. Reserve 0x4c00..0x5bff
        // above both the 5:5:4 range and the -8 layered-surface tag.
        if(root.r==root.g && root.g==root.b)
            return -f16tof32(0x4c00u+uint(round(root.r*4095.f)));
        uint3 q=uint3(round(root*float3(31,31,15)));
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
