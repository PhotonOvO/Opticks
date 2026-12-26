// Metal preview filter. Linear demodulated radiance, not NRD encoded signals.
// Two 24-byte records per pixel, alternating on successful frame submission.
RWByteAddressBuffer filterHistory DEMO_REGISTER(u18);

uint2 packHalf4(float4 value)
{
    uint4 h=f32tof16(clamp(value,-65504.0,65504.0));
    return h.xy | (h.zw << 16);
}
float4 unpackHalf4(uint2 h)
{
    return f16tof32(uint4(h & 65535u,h >> 16));
}

void filterMetal(uint2 p)
{
    float4 guide=normalGuide[p];
    float depth=viewZ[p];
    if(depth>=1e7){
        filteredDiffuse[p]=0;
        filteredSpecular[p]=0;
    }
    float3 d=0,s=0;
    float wd=0,ws=0;
    // A small bilateral footprint limits cross-edge bleeding. Narrow it for glossy rays.
    for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++){
        int2 q=int2(p)+int2(x,y);
        if(any(q<0) || any(q>=int2(sizePx())))continue;
        float4 g=normalGuide[q];
        float w=exp2(-float(x*x+y*y)-abs(viewZ[q]-depth)*48.0/max(depth,.01));
        w*=pow(saturate(dot(g.xyz,guide.xyz)),32.0);
        float sw=w*exp2(-16.0*abs(g.w-guide.w));
        if(x==0 && y==0){w=1;sw=1;}
        else sw*=saturate(guide.w*3.0);
        d+=diffuseInput[q].rgb*w;
        s+=specularInput[q].rgb*sw;
        wd+=w;ws+=sw;
    }
    d/=wd;s/=ws;
    uint frame=uint(introConst.params0.y)&1u;
    uint pitch=sizePx().x, pixels=pitch*sizePx().y;
    int2 old=int2(floor(float2(p)+.5+motionGuide[p].xy*sizePx()));
    float n=1;
    if(introConst.params3.x>0 && depth<1e7 && all(old>=0) && all(old<int2(sizePx()))){
        uint address=24u*((1u-frame)*pixels+uint(old.y)*pitch+uint(old.x));
        float4 prev=unpackHalf4(filterHistory.Load2(address+16));
        if(dot(prev.xyz,guide.xyz)>.94 && abs(prev.w-depth)<.03*depth){
            float4 prevD=unpackHalf4(filterHistory.Load2(address));
            n=min(prevD.a+1,16.0);
            d=lerp(prevD.rgb,d,1/n);
            float2 mv=(flags()&128u)!=0?motionGuide[p].xy:reflectionMotion(p,unprojectRt(p,max(zBuffer[p],.0001)),guide.w,
                                       specularGI[p].w,motionGuide[p].xy);
            int2 specOld=int2(floor(float2(p)+.5+mv*sizePx()));
            if(all(specOld>=0) && all(specOld<int2(sizePx()))){
                uint base=24u*((1u-frame)*pixels+uint(specOld.y)*pitch+uint(specOld.x));
                float4 prevS=unpackHalf4(filterHistory.Load2(base+8));
                float4 surface=unpackHalf4(filterHistory.Load2(base+16));
                if(dot(surface.xyz,guide.xyz)>.94 && abs(surface.w-depth)<.03*depth && abs(prevS.a-guide.w)<.08)
                    s=lerp(prevS.rgb,s,1/min(n,2.0+10.0*guide.w));
            }
        }
    }
    uint dst=24u*(frame*pixels+p.y*pitch+p.x);
    filterHistory.Store2(dst,packHalf4(float4(d,n)));
    filterHistory.Store2(dst+8,packHalf4(float4(s,guide.w)));
    filterHistory.Store2(dst+16,packHalf4(float4(guide.xyz,depth)));
    filteredDiffuse[p]=float4(d,1);
    filteredSpecular[p]=float4(s,1);
}
