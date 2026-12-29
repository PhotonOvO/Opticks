#include "../frontier_cache_layout.h"

// Each generation stores outgoing radiance from the suffix *after* next
// event estimation at the first secondary vertex. The angular histogram
// measures the contribution to that radiance from incident directions. It
// is not radiance incident on the primary surface or a second direct term.
struct CacheRecord {
    uint4 identity; // signed grid xyz, exact instance
    uint features;  // quantized normal, exit direction, material and level
    uint count,age;
    uint reach;
    float3 mean;
    float variance;
    float4 negativeZ,positiveZ;
};

uint cacheSlots(){return cellMinSlots<<((flags()>>18)&15u);}
uint pixelStorage(){return sizePx().x*sizePx().y*((flags()&8u)?40u:32u);}
uint cacheAddress(uint slot,uint previous){
    return pixelStorage()+cellBytes*(slot+cacheSlots()*((uint(introConst.params0.y)^previous)&1u));
}
uint scrambleCell(uint v){
    v^=v>>16; v*=0x7feb352du; v^=v>>15; v*=0x846ca68bu; return v^(v>>16);
}
uint cellHash(uint4 identity,uint features){
    uint h=scrambleCell(identity.x*73856093u^identity.y*19349663u^identity.z*83492791u);
    return scrambleCell(h^scrambleCell(identity.w+0x632be59bu)^scrambleCell(features))&(cacheSlots()-1u);
}
uint cubeFace(float3 d){
    uint axis=abs(d.x)>=abs(d.y)?0u:1u;
    if(abs(d.z)>abs(d[axis]))axis=2;
    return 2*axis+uint(d[axis]<0);
}
uint octant(float3 d){return uint(d.x>0)+2u*uint(d.y>0)+4u*uint(d.z>0);}
uint cacheFeatures(IntroHit h,float3 V,uint level){
    float3 n=h.shadingNormal;
    float2 o=n.xy/max(1e-8,abs(n.x)+abs(n.y)+abs(n.z));
    if(n.z<0)o=(1-abs(o.yx))*float2(o.x>=0?1:-1,o.y>=0?1:-1);
    uint2 normal=uint2(31*saturate(.5+.5*o)+.5);
    uint3 tint=uint3(saturate(h.albedo)*7+.5);
    uint angle=min(uint(saturate(dot(n,V))*4),3u);
    uint material=uint(7*saturate(h.roughness)+.5)|(uint(3*saturate(h.metallic)+.5)<<3);
    return 0x80000000u|normal.x|(normal.y<<5)|(cubeFace(V)<<10)|(angle<<13)|
        (material<<15)|(tint.x<<20)|(tint.y<<23)|(tint.z<<26)|(level<<29);
}
bool cacheIdentity(IntroHit h,float3 V,uint stream,out uint4 identity,out uint features){
    identity=0;features=0;
    float d=length(h.position-introConst.cameraPosition.xyz);
    // Cross-fade adjacent resolutions with a deterministic independent draw.
    // Never interpolate across different normals or identities.
    float u=float(scrambleCell(stream^randomFrame())>>8)/16777216.f;
    uint level=uint(u<smoothstep(5.,7.,d))+uint(u<smoothstep(14.,18.,d));
    float3 g=floor(h.position*float(4u>>level));
    if(!all(isfinite(g)) || any(abs(g)>=4194304.f))return false;
    identity=uint4(asuint(int3(g)),h.instance);
    features=cacheFeatures(h,V,level);
    return true;
}

uint4 interpolateCell(IntroHit h,uint stream,uint4 identity,uint level){
    // Stochastic bilinear interpolation in the dominant tangent plane.
    // One lookup per path. Never perturb the depth axis across thin walls.
    uint face=cubeFace(h.geoNormal)>>1;
    uint key=scrambleCell(stream+0x9e3779b9u*randomFrame());
    float3 shift=0;
    shift[(face+1)%3]=float(key&65535u)/65536.f-.5f;
    shift[(face+2)%3]=float(key>>16)/65536.f-.5f;
    float3 coord=h.position*float(4u>>level);
    int3 delta=int3(floor(frac(coord)+shift));
    identity.xyz=asuint(asint(identity.xyz)+delta);
    return identity;
}

uint2 packWeights(float4 values){
    uint4 v=f32tof16(clamp(values,0,65504));
    return v.xy|(v.zw<<16);
}
float4 unpackWeights(uint2 weights){return f16tof32(uint4(weights&65535u,weights>>16));}
CacheRecord readCell(uint address){
    CacheRecord c=(CacheRecord)0;
    uint4 m=history.Load4(address+16);
    if(m.x==0)return c;
    c.identity=history.Load4(address);
    c.features=m.x;c.count=m.y&65535u;c.age=m.y>>16;
    c.reach=m.z;
    float4 f=asfloat(history.Load4(address+32));
    c.mean=f.xyz;c.variance=f.w;
    uint4 bins=history.Load4(address+48);
    c.negativeZ=unpackWeights(bins.xy);c.positiveZ=unpackWeights(bins.zw);
    return c;
}
void storeCell(uint address,CacheRecord c){
    history.Store4(address+16,uint4(c.features,c.count|(c.age<<16),c.reach,0));
    if(c.features==0)return;
    history.Store4(address,c.identity);
    history.Store4(address+32,asuint(float4(c.mean,c.variance)));
    history.Store4(address+48,uint4(packWeights(c.negativeZ),packWeights(c.positiveZ)));
}
// Upper bounds per axis include every suffix segment and shadow ray.
// Round up in log space. A long vertical shadow must not invalidate every
// horizontally separated room. Merge encoded bounds without requantizing.
uint3 extentBits(uint v){return uint3(v,v>>10,v>>20)&1023u;}
uint extentWord(uint3 v){return v.x|(v.y<<10)|(v.z<<20);}
uint encodeReach(float3 reach){
    return extentWord(uint3(min(1023.,ceil(32*log2(1+max(0.,reach))+.001))));
}
bool localEditHits(CacheRecord c){
    uint level=(c.features>>29)&3u;
    float width=float(1u<<level)*.25;
    float3 lo=float3(asint(c.identity.xyz))*width;
    float3 radius=exp2(float3(extentBits(c.reach))/32.)-1;
    return all(lo-radius<=previousInstances[5].xyz) && all(lo+width+radius>=previousInstances[4].xyz);
}
CacheRecord previousCell(uint slot){
    if(!(flags()&4194304u))return (CacheRecord)0;
    CacheRecord c=readCell(cacheAddress(slot,1));
    if(!c.features || c.age>=cellLifetime || ((flags()&16384u) && localEditHits(c)))
        return (CacheRecord)0;
    return c;
}
void prepareCell(uint slot){
    CacheRecord c=previousCell(slot);
    if(c.features){
        ++c.age;
        countEvent(cellCounters+12);
    }else if(flags()&4194304u){
        uint2 m=history.Load2(cacheAddress(slot,1)+16);
        if(m.x){
            countEvent(cellCounters+5);
            countEvent(cellCounters+((m.y>>16)>=cellLifetime?13u:14u));
        }
    }
    storeCell(cacheAddress(slot,0),c);
}
bool sameCell(CacheRecord c,uint4 identity,uint features){
    return c.features==features && all(c.identity==identity);
}
bool refreshCell(uint slot,CacheRecord c){
    float relative=c.variance/max(1.e-5,pow(.03+luminanceRt(c.mean),2.));
    uint period=c.count>=4 && relative<.15 ? 8 : c.count<2 || relative>.8 ? 2 : 4;
    const uint phase=slot+uint(introConst.params0.y);
    bool due=c.age+1>=period || (phase&(period-1))==0;
    if(!due)return false;
    // Age limits still apply to high-variance and long-idle records.
    uint extended=min(cellLifetime,period<<(reuseOptions()>>5));
    if(c.age+1>=extended || (phase&(extended-1))==0)return true;
    if(!pathPass())countEvent(budgetCounters+16);
    return false;
}

// Two candidate rows per stream. The candidate DI array is dead after
// the direct pass. The middle adaptive-moment region must stay intact.
uint nominationShift(){return scrambleCell(randomFrame());}
void nominateCell(uint id,uint4 identity,uint features,float3 value,uint direction,float3 reach){
    uint slot=cellHash(identity,features);
    uint rank=((id+nominationShift())*0x9e3779b9u)&0x1fffffffu;
    uint old;
    candidates.Store4(16*id,identity);
    candidates.Store4(pixelStorage()+16*id,uint4(features,packRadiance(value),direction,encodeReach(reach)));
    history.InterlockedMax(cacheAddress(slot,0)+28,rank+1,old);
    countEvent(cellCounters+3);
}
void resolveCell(uint slot){
    uint address=cacheAddress(slot,0);
    uint winner=history.Load(address+28);
    if(!winner)return;
    uint id=(((winner-1)*0x144cbc89u)-nominationShift())&0x1fffffffu;
    if(id>=2*sizePx().x*sizePx().y){countEvent(cellCounters+7);return;}
    uint4 identity=candidates.Load4(16*id);
    uint4 payload=candidates.Load4(pixelStorage()+16*id);
    if(cellHash(identity,payload.x)!=slot || !payload.x || payload.z>=8){
        countEvent(cellCounters+7);return;
    }
    CacheRecord c=previousCell(slot);
    if(!sameCell(c,identity,payload.x)){
        if(c.features)countEvent(cellCounters+4);
        c=(CacheRecord)0;
        c.identity=identity;c.features=payload.x;
    }
    float3 sampleValue=unpackRadiance(payload.y);
    float y=luminanceRt(sampleValue);
    c.count=min(65535u,c.count+1u);
    c.age=0;
    c.reach=extentWord(max(extentBits(c.reach),extentBits(payload.w)));
    float a=1./float(min(c.count,cellHistory));
    float delta=y-luminanceRt(c.mean);
    c.mean=lerp(c.mean,sampleValue,a);
    c.variance=max(0.,(1-a)*c.variance+a*delta*(y-luminanceRt(c.mean)));
    c.negativeZ*=1-a;
    c.positiveZ*=1-a;
    if(payload.z<4)c.negativeZ[payload.z]+=a*y;
    else c.positiveZ[payload.z-4]+=a*y;
    storeCell(address,c);
    countEvent(cellCounters+6);
}

// Cell views expose physical slots in row-major order, with no filtering
// or camera reprojection. Zero denotes an unoccupied record.
float3 inspectCell(uint slot,uint view){
    if(!(flags()&4u) || slot>=cacheSlots())return 0;
    CacheRecord c=readCell(cacheAddress(slot,0));
    if(!c.features)return 0;
    if(view==25)return c.mean;
    if(view==26)return float3(c.count,c.variance,c.age);
    if(view==27)return float3((c.features>>10)&7u,(c.features>>29)&3u,c.identity.w);
    if(view==28)return float3(asint(c.identity.xyz));
    float4 b=c.negativeZ+c.positiveZ;
    return float3(b.y+b.w,b.x+b.w,dot(c.positiveZ,float4(1)));
}
