#ifndef FRONTIER_VIRTUAL_MATERIALS
#define FRONTIER_VIRTUAL_MATERIALS

// A frame-local histogram records requested *virtual* texels, before
// fallback can redirect the read. The two counters distinguish visibility
// and secondary paths. Slot zero in a non-virtual scene is never accessed.
#ifdef INTRO_REFERENCE_ENABLED
#ifdef FRONTIER_HYBRID
#if defined(FRONTIER_METAL_PREVIEW)
RWByteAddressBuffer pageFeedback DEMO_REGISTER(u19);
#elif defined(FRONTIER_METAL_FX)
RWByteAddressBuffer pageFeedback DEMO_REGISTER(u18);
#else
[[vk::binding(17,1)]] RWByteAddressBuffer pageFeedback DEMO_REGISTER(u17);
#endif
#else
[[vk::binding(1,1)]] RWByteAddressBuffer pageFeedback DEMO_REGISTER(u1);
#endif
#define VT_FEEDBACK pageFeedback
#elif defined(DEMO_D3D12)
[[vk::binding(2,0)]] RWByteAddressBuffer pageFeedback;
#define VT_FEEDBACK pageFeedback
#elif defined(FRONTIER_VT_FEEDBACK)
#ifdef FRONTIER_VB_MATERIALS
#define VT_FEEDBACK materials.pageFeedback
#else
#define VT_FEEDBACK materialResources.pageFeedback
#endif
#endif

// The physical table itself is linear RGBA8, one little-endian uint per
// texel. Never filter the table or use its dimensions for UV derivatives.
static const uint vtTag=0x40000000u;
bool vtImage(uint index) { return (index&vtTag)!=0; }
uint vtSlot(uint index) { return index&~vtTag; }
uint2 vtPair(uint packed) {return uint2(packed&65535,packed>>16);}
#ifdef INTRO_REFERENCE_ENABLED
#define VT_TEX(i) introBindlessTextures[NonUniformResourceIndex(i)]
#define VT_LOAD(i,p) VT_TEX(i).Load(p)
#define VT_FETCH(i,p) VT_TEX(i).SampleLevel(introLinear,p,0)
#elif defined(DEMO_METAL)
#ifdef FRONTIER_VB_MATERIALS
#define VT_MATERIALS materials
#else
#define VT_MATERIALS materialResources
#endif
#define VT_TEX(i) VT_MATERIALS.textures[i]
#define VT_LOAD(i,p) VT_TEX(i).Load(p)
#define VT_FETCH(i,p) VT_TEX(i).SampleLevel(VT_MATERIALS.sampler,p,0)
#else
#ifdef FRONTIER_VB_MATERIALS
#define VT_TEX(i) textures[DEMO_NON_UNIFORM_RESOURCE_INDEX(i)]
#else
#define VT_TEX(i) inTexture[DEMO_NON_UNIFORM_RESOURCE_INDEX(i)]
#endif
#define VT_LOAD(i,p) combinedTextureLoad(VT_TEX(i),p)
#define VT_FETCH(i,p) VT_TEX(i).SampleLevel(p,0)
#endif

uint vtRead(uint slot,uint offset) {
    int3 p=int3(offset&63,offset>>6,0);
    uint4 b=uint4(VT_LOAD(slot,p)*255.+.5);
    return b.x|(b.y<<8)|(b.z<<16)|(b.w<<24);
}
struct VTSource {
    uint slot,atlas,last,first,ray,tile,coverage,rayFloor;
    uint2 size;
    float2 invAtlas;
};
float4 vtLevel(VTSource source,float2 uv,uint mip) {
    // Translate each tap independently. A parent need not have the same
    // page coordinates, especially for odd and non-power-of-two dimensions.
    // If the working set exceeds the pool, ask for the nearest shared
    // ancestor for *missing* secondary taps. Keep sampling any already
    // available finer page. Primary shading and coverage never coarsen.
    bool requested=false;
    [loop]
    for(uint level=mip;level<=source.last;++level) {
        uint2 size=max(source.size>>level,1u);
        float2 texel=frac(uv)*float2(size);
        uint2 block=min(uint2(texel),size-1u)/source.tile;
        uint address=vtRead(source.slot,4+level)+block.x+block.y*((size.x+source.tile-1u)/source.tile);
        uint xy=vtRead(source.slot,address);
#ifdef VT_FEEDBACK
        if(!requested) {
            uint unused;
            uint offset=16u+12u*(source.first+address-20u);
            if(level==mip && source.ray)
                VT_FEEDBACK.InterlockedAdd(offset+8u,1u,unused);
            if(xy!=0 || level>=source.rayFloor) {
                VT_FEEDBACK.InterlockedAdd(offset+source.ray,1u,unused);
                requested=true;
            }
        }
#endif
        if(xy!=0) {
            // A half-texel either side of the inner rectangle intersects
            // the wrapped gutter, never the neighboring physical slot.
            float2 pos=(float2(vtPair(xy))+texel-float2(block*source.tile))*source.invAtlas;
            return VT_FETCH(source.atlas,pos);
        }
    }
    return float4(1,0,1,1); // Only a malformed/missing pinned tail reaches this.
}

float vtAlphaCode(uint slot,uint descriptor,uint header,uint pixel) {
    uint bits=header&15u;
    uint packed=vtRead(slot,(header>>4)+(pixel*bits)/32u);
    uint value=(packed>>((pixel*bits)&31u))&((1u<<bits)-1u);
    if(bits<8u) {
        uint palette=vtRead(slot,descriptor+1u+(value/4u));
        value=(palette>>((value&3u)*8u))&255u;
    }
    return float(value)/255.;
}
float vtCoverage(VTSource source,float2 uv,uint level) {
    uint descriptor=source.coverage+5u*level;
    uint header=vtRead(source.slot,descriptor);
    uint2 size=max(source.size>>level,1u);
    float2 p=frac(uv)*float2(size)-.5;
    uint2 a=uint2(int2(floor(p))+int2(size))%size;
    uint2 b=(a+1u)%size;
    float2 f=frac(p);
    float lo=lerp(vtAlphaCode(source.slot,descriptor,header,a.x+a.y*size.x),
                  vtAlphaCode(source.slot,descriptor,header,b.x+a.y*size.x),f.x);
    float hi=lerp(vtAlphaCode(source.slot,descriptor,header,a.x+b.y*size.x),
                  vtAlphaCode(source.slot,descriptor,header,b.x+b.y*size.x),f.x);
    return lerp(lo,hi,f.y);
}
float4 vtTap(VTSource source,float2 uv,uint level,bool coverageOnly) {
    float4 sample=1;
    if(!coverageOnly || !source.coverage)sample=vtLevel(source,uv,level);
    if(source.coverage)sample.a=vtCoverage(source,uv,level);
    return sample;
}
float4 vtSample(uint index,float2 uv,float2 gu,float2 gv,float explicitMip,bool coverageOnly=false) {
    VTSource source;
    source.slot=vtSlot(index);
    uint mapping=vtRead(source.slot,3);
    source.first=mapping&0x7fffffffu;
    source.tile=(mapping&0x80000000u)!=0u?62u:64u;
#ifdef FRONTIER_HYBRID
    source.ray=4;
#elif defined(INTRO_REFERENCE_ENABLED)
    source.ray=explicitMip<0?0:4;
#else
    source.ray=0;
#endif
    source.rayFloor=0;
#ifdef VT_FEEDBACK
    if(source.ray)source.rayFloor=VT_FEEDBACK.Load(0);
#endif
    source.size=vtPair(vtRead(source.slot,0));
    source.invAtlas=1./float2(vtPair(vtRead(source.slot,1)));
    uint target=vtRead(source.slot,2);
    source.atlas=source.slot+(target&1023u);
    source.coverage=target>>10;
    source.last=firstbithigh(max(source.size.x,source.size.y));
    float lod=explicitMip;
    float2 axis=0;
    uint taps=1;
    if(explicitMip<0) {
        // Principal axes of the UV Jacobian in virtual texels. Keep the
        // major axis in UV space so anisotropic taps survive repeat seams.
        float2 u=gu*float2(source.size),v=gv*float2(source.size);
#ifdef INTRO_REFERENCE_ENABLED
        // The independent tracer binds a trilinear sampler. Keep its
        // isotropic footprint and the explicit mip of secondary rays.
        lod=.5*log2(max(1.,max(dot(u,u),dot(v,v))));
#else
        float a=dot(u,u),b=dot(u,v),c=dot(v,v);
        float delta=length(float2(a-c,2*b));
        float major=sqrt(max(.5*(a+c+delta),0.));
        float minor=sqrt(max(.5*(a+c-delta),0.));
        float radius=max(1.,max(minor,major/8.));
        lod=log2(radius);
        taps=uint(clamp(ceil(major/radius-.001),1.,8.));
        float2 dir=(a>c)?float2(.5*(a-c+delta),b):float2(b,.5*(c-a+delta));
        dir*=rsqrt(max(dot(dir,dir),1.e-24));
        axis=gu*dir.x+gv*dir.y;
#endif
    }
    lod=clamp(lod,0.,float(source.last));
    uint low=uint(lod);
    float4 sum=0;
    [loop]
    for(uint i=0;i<taps;++i) {
        float2 p=uv+axis*((float(i)+.5)/float(taps)-.5);
        float4 value=vtTap(source,p,low,coverageOnly);
        if(frac(lod)>0)value=lerp(value,vtTap(source,p,low+1,coverageOnly),frac(lod));
        sum+=value;
    }
    return sum/float(taps);
}
#ifdef VT_FEEDBACK
#undef VT_FEEDBACK
#endif
#undef VT_LOAD
#undef VT_FETCH
#undef VT_TEX
#ifdef VT_MATERIALS
#undef VT_MATERIALS
#endif
#endif
