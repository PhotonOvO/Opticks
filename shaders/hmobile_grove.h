// Exact binary cutoffs on the grove materials. The alpha test
// still uses the same cutoff in the colour and shadow passes.
bool grovePlant(int mode, float cutoff)
{
    return (mode==1 && (cutoff==.421875 || cutoff==.453125)) || (mode==0 && cutoff==.40625);
}

float3 groveWind(float3 point, float localHeight, float2 uv, float cutoff, float t)
{
    float along=dot(point.xz,float2(.76,.43));
    float gust=.65+.35*sin(.79*t-.32*along+.43*sin(.35*point.z));
    float wave=sin(1.71*t-.75*along)+.34*sin(3.31*t+point.z);
    float flutter=sin(t*5.3+2.4*along+point.y*2.);
    // Opaque shrub leaves and their woody stems share the same bend at
    // each height. Their UVs address colours, not wind weights.
    if(cutoff==.40625)
    {
        float bend=.024*smoothstep(.05,1.18,localHeight)*gust*wave;
        return float3(bend,-.09*abs(bend),.36*bend);
    }
    float stem=smoothstep(0.,.32,localHeight)*saturate(1.-uv.y);
    // The linden atlas has one row. Its bottom vertices are fixed to
    // the branch in the camera, motion-vector and shadow passes.
    float weight=cutoff==.453125 ? .043*smoothstep(.6,8.,localHeight)*saturate((.998-uv.y)/.996) : .037*stem;
    float sway=weight*gust*(wave+.32*flutter*(1.-saturate(uv.y)));
    return float3(sway, -.11*abs(sway), .37*sway+.16*weight*flutter);
}
