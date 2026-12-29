// The path ID is stable within a batch. Only compacted index lists move.
// All offsets in frontier_wave_layout.h are shared with the allocator.
void storePath(uint a,TraceState s){
    tiles.Store4(a,uint4(s.pixel,s.sampleIndex,s.depth,s.rng.state));
    tiles.Store4(a+16,uint4(asuint(s.origin),s.kind));
    tiles.Store4(a+32,asuint(float4(s.direction,s.previousPdf)));
    tiles.Store4(a+48,asuint(float4(s.weight,s.minPdf)));
    // The independently updated visit word lives at +68. Never clear
    // it when serializing a continuation or finishing a path.
#ifndef FRONTIER_SIMPLE_OPAQUE
    tiles.Store(a+64,s.media.count);
    tiles.Store4(a+80,uint4(s.media.ids[0],s.media.ids[1],s.media.ids[2],s.media.ids[3]));
#endif
    tiles.Store4(a+96,asuint(float4(s.result,s.firstDistance)));
    tiles.Store4(a+112,uint4(asuint(s.displacement),s.writeKey));
    tiles.Store4(a+128,uint4(asuint(s.areaDirect),s.writeLocation));
    tiles.Store4(a+144,uint4(asuint(s.prefix),s.cacheOctant));
    tiles.Store4(a+160,uint4(asuint(s.prefixWeight),asuint(s.cacheReach.x)));
    tiles.Store4(a+176,uint4(asuint(s.cacheGrid),asuint(s.cacheReach.y)));
    tiles.Store4(a+192,uint4(asuint(s.V),asuint(s.cacheReach.z)));
}
TraceState loadPath(uint a){
    TraceState s;
    uint4 u=tiles.Load4(a);
    s.pixel=u.x;s.sampleIndex=u.y;s.depth=u.z;s.rng.state=u.w;
    u=tiles.Load4(a+16); s.origin=asfloat(u.xyz);s.kind=u.w;
    float4 f=asfloat(tiles.Load4(a+32)); s.direction=f.xyz;s.previousPdf=f.w;
    f=asfloat(tiles.Load4(a+48)); s.weight=f.xyz;s.minPdf=f.w;
#ifdef FRONTIER_SIMPLE_OPAQUE
    s.media=(MediumStack)0;
#else
    s.media.count=tiles.Load(a+64);
    u=tiles.Load4(a+80);
    s.media.ids[0]=u.x;s.media.ids[1]=u.y;s.media.ids[2]=u.z;s.media.ids[3]=u.w;
#endif
    f=asfloat(tiles.Load4(a+96)); s.result=f.xyz;s.firstDistance=f.w;
    u=tiles.Load4(a+112); s.displacement=asfloat(u.xyz);s.writeKey=u.w;
    u=tiles.Load4(a+128); s.areaDirect=asfloat(u.xyz);s.writeLocation=u.w;
    u=tiles.Load4(a+144); s.prefix=asfloat(u.xyz);s.cacheOctant=u.w;
    u=tiles.Load4(a+160); s.prefixWeight=asfloat(u.xyz);s.cacheReach.x=asfloat(u.w);
    u=tiles.Load4(a+176); s.cacheGrid=asint(u.xyz);s.cacheReach.y=asfloat(u.w);
    f=asfloat(tiles.Load4(a+192)); s.V=f.xyz;s.cacheReach.z=f.w;
    return s;
}

// A miss or shadow ray only changes radiance and cache bounds. Avoid
// overwriting the full path and every previous material at each stage.
void storeRadiance(uint a,TraceState s){
    tiles.Store3(a+96,asuint(s.result));
    if(s.writeKey){
        tiles.Store(a+172,asuint(s.cacheReach.x));
        tiles.Store(a+188,asuint(s.cacheReach.y));
        tiles.Store(a+204,asuint(s.cacheReach.z));
    }
}
void storeShadedPath(uint a,TraceState s){
    tiles.Store(a+12,s.rng.state);
    tiles.Store3(a+48,asuint(s.weight));
    tiles.Store4(a+96,asuint(float4(s.result,s.firstDistance)));
    if(!s.depth){
        tiles.Store3(a+112,asuint(s.displacement));
        tiles.Store3(a+128,asuint(s.areaDirect));
    }
    if(s.writeKey){
        tiles.Store(a+172,asuint(s.cacheReach.x));
        tiles.Store(a+188,asuint(s.cacheReach.y));
    }
    tiles.Store4(a+192,uint4(asuint(s.V),asuint(s.cacheReach.z)));
}

// Raw barycentrics are consumed during shadePath. A carried shading
// vertex contains the evaluated frame, not a new triangle interpolation.
void storeVertex(uint a,IntroHit h){
    tiles.Store4(a,asuint(float4(h.position,h.t)));
    tiles.Store4(a+16,uint4(asuint(h.geoNormal),h.instance));
    tiles.Store4(a+32,asuint(float4(h.shadingNormal,h.roughness)));
    tiles.Store4(a+48,asuint(float4(h.albedo,h.metallic)));
    tiles.Store4(a+64,uint4(asuint(h.emissive),h.primitive));
    tiles.Store4(a+80,asuint(float4(h.specularF0,h.transmission)));
    tiles.Store4(a+96,asuint(float4(h.coatNormal,h.coat)));
    tiles.Store4(a+112,asuint(float4(h.absorption,h.thickness)));
    tiles.Store4(a+128,asuint(float4(h.eta,h.ior,h.coatRoughness,float(uint(h.frontFace)+2u*uint(h.specGloss)))));
}
IntroHit loadVertex(uint a){
    IntroHit h=(IntroHit)0;
    h.hit=true;
    float4 f=asfloat(tiles.Load4(a)); h.position=f.xyz;h.t=f.w;
    uint4 u=tiles.Load4(a+16); h.geoNormal=asfloat(u.xyz);h.instance=u.w;
    f=asfloat(tiles.Load4(a+32)); h.shadingNormal=f.xyz;h.roughness=f.w;
    f=asfloat(tiles.Load4(a+48)); h.albedo=f.xyz;h.metallic=f.w;
    u=tiles.Load4(a+64); h.emissive=asfloat(u.xyz);h.primitive=u.w;
    f=asfloat(tiles.Load4(a+80)); h.specularF0=f.xyz;h.transmission=f.w;
    f=asfloat(tiles.Load4(a+96)); h.coatNormal=f.xyz;h.coat=f.w;
    f=asfloat(tiles.Load4(a+112)); h.absorption=f.xyz;h.thickness=f.w;
    f=asfloat(tiles.Load4(a+128)); h.eta=f.x;h.ior=f.y;h.coatRoughness=f.z;h.frontFace=(uint(f.w)&1u)!=0;h.specGloss=f.w>=2;
#ifdef FRONTIER_SIMPLE_OPAQUE
    h.transmission=0;h.thickness=0;h.coat=0;
#ifdef FRONTIER_RESIDENT_NO_EMITTERS
    h.emissive=0;
#endif
#endif
    return h;
}
void storeIntersection(uint a,FrontierIntersection h){
    tiles.Store4(a,uint4(h.instance,h.primitive,asuint(h.t),asuint(h.bary.x)));
    tiles.Store(a+16,asuint(h.bary.y));
}
FrontierIntersection loadIntersection(uint a){
    FrontierIntersection h;
    uint4 u=tiles.Load4(a);
    h.instance=u.x;h.primitive=u.y;h.t=asfloat(u.z);
    h.bary=asfloat(uint2(u.w,tiles.Load(a+16)));
    return h;
}
void storeLight(uint a,ShadowRay ray){
    tiles.Store4(a,asuint(float4(ray.L,ray.distance)));
    tiles.Store4(a+16,asuint(float4(ray.rgb,ray.factor)));
}
ShadowRay loadLight(uint a){
    ShadowRay ray;
    float4 d=asfloat(tiles.Load4(a)),v=asfloat(tiles.Load4(a+16));
    ray.L=d.xyz;ray.distance=d.w;ray.rgb=v.xyz;ray.factor=v.w;
    return ray;
}
struct WaveSum {
    float3 signal;
    float distance;
    float3 area;
    uint samples;
    float3 displacement;
    IntroRng rng;
};
void storeSum(uint a,WaveSum sum){
    tiles.Store4(a,asuint(float4(sum.signal,sum.distance)));
    tiles.Store4(a+16,uint4(asuint(sum.area),sum.samples));
    tiles.Store4(a+32,uint4(asuint(sum.displacement),sum.rng.state));
}
WaveSum loadSum(uint a){
    WaveSum sum;
    float4 f=asfloat(tiles.Load4(a)); sum.signal=f.xyz;sum.distance=f.w;
    uint4 u=tiles.Load4(a+16); sum.area=asfloat(u.xyz);sum.samples=u.w;
    u=tiles.Load4(a+32); sum.displacement=asfloat(u.xyz);sum.rng.state=u.w;
    return sum;
}
