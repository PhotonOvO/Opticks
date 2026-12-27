// Frontier's raster primary and DXR secondary integrator. All radiance is scene-linear.
#define FRONTIER_HYBRID 1
#include "frontier_output.h"
#include "intro/intro_reference_pt.slang"
#ifndef FRONTIER_METAL_PREVIEW
#include "NRD.hlsli"
#endif

// MSC uses fixed HLSL registers. Preserve the reflected D3D12 registers
// and the SPIR-V bindings used by the D3D12 layout mapper.
#ifdef FRONTIER_METAL_FX
#define FRONTIER_MSC_REGISTER(slot) DEMO_REGISTER(slot)
#else
#define FRONTIER_MSC_REGISTER(slot)
#endif
[[vk::binding(8,0)]] StructuredBuffer<float4> previousInstances FRONTIER_MSC_REGISTER(t8);
[[vk::binding(10,0)]] Texture2D<float> zBuffer FRONTIER_MSC_REGISTER(t10);
[[vk::binding(11,0)]] Texture2D<float4> baseRough FRONTIER_MSC_REGISTER(t11);
[[vk::binding(12,0)]] Texture2D<float4> normalMetal FRONTIER_MSC_REGISTER(t12);
[[vk::binding(13,0)]] Texture2D<float4> emissionBuffer FRONTIER_MSC_REGISTER(t13);
[[vk::binding(14,0)]] Texture2D<float2> motionBuffer FRONTIER_MSC_REGISTER(t14);
[[vk::binding(15,0)]] ByteAddressBuffer surfaces FRONTIER_MSC_REGISTER(t15);
[[vk::binding(0,1)]] RWTexture2D<float4> hdr FRONTIER_MSC_REGISTER(u0);
[[vk::binding(1,1)]] RWTexture2D<float4> diffuseInput FRONTIER_MSC_REGISTER(u1);
[[vk::binding(2,1)]] RWTexture2D<float4> specularInput FRONTIER_MSC_REGISTER(u2);
[[vk::binding(3,1)]] RWTexture2D<float4> normalGuide FRONTIER_MSC_REGISTER(u3);
[[vk::binding(4,1)]] RWTexture2D<float> viewZ FRONTIER_MSC_REGISTER(u4);
[[vk::binding(5,1)]] RWTexture2D<float4> motionGuide FRONTIER_MSC_REGISTER(u5);
[[vk::binding(6,1)]] RWTexture2D<float4> filteredDiffuse FRONTIER_MSC_REGISTER(u6);
[[vk::binding(7,1)]] RWTexture2D<float4> filteredSpecular FRONTIER_MSC_REGISTER(u7);
[[vk::binding(8,1)]] RWTexture2D<float4> directDiff FRONTIER_MSC_REGISTER(u8);
[[vk::binding(9,1)]] RWTexture2D<float4> directSpec FRONTIER_MSC_REGISTER(u9);
[[vk::binding(10,1)]] RWTexture2D<float4> diffuseGI FRONTIER_MSC_REGISTER(u10);
[[vk::binding(11,1)]] RWTexture2D<float4> specularGI FRONTIER_MSC_REGISTER(u11);
[[vk::binding(12,1)]] RWByteAddressBuffer history FRONTIER_MSC_REGISTER(u12);
[[vk::binding(13,1)]] RWByteAddressBuffer candidates FRONTIER_MSC_REGISTER(u13);
[[vk::binding(14,1)]] RWByteAddressBuffer tiles FRONTIER_MSC_REGISTER(u14);
[[vk::binding(15,1)]] RWByteAddressBuffer arguments FRONTIER_MSC_REGISTER(u15);
[[vk::binding(16,1)]] RWByteAddressBuffer metrics FRONTIER_MSC_REGISTER(u16);

#ifdef FRONTIER_METAL_FX
RWTexture2D<float> specularDistance DEMO_REGISTER(u17);
#endif
#undef FRONTIER_MSC_REGISTER

uint2 sizePx(){return uint2(introConst.extentAndInv.xy);}

uint offsetOf(uint2 p){return 32u*(p.y*sizePx().x+p.x);}
uint flags(){return uint(introConst.params0.z);}
void countEvent(uint index){uint old;metrics.InterlockedAdd(index*4u,1u,old);}
float luminanceRt(float3 c){return dot(c,float3(.2126,.7152,.0722));}
float3 originOf(IntroHit h){return introOffsetRay(h.position,h.geoNormal)+h.geoNormal*introConst.params1.y;}
float3 unprojectRt(uint2 p,float depth){
    float2 uv=(float2(p)+.5)/introConst.extentAndInv.xy;
    float4 v=mul(introConst.inverseViewProjection,float4(demoFramebufferUvToNdc(uv),depth,1));
    return v.xyz/v.w;
}
// A planar reflector's virtual image lies beyond the primary hit on
// the eye ray. Project Q = P + (P-eye)*distance/|P-eye| in previous
// clip space. Surface motion already gives previous P.xy/P.w.
float2 reflectionMotion(uint2 p,float3 position,float rough,float distanceRt,float2 surface){
    if((flags()&64u)==0 || introConst.params3.x==0 ||
       rough>=.5 || distanceRt<=0 || normalMetal[p].w<0)return surface;
    float2 uv=(float2(p)+.5)/introConst.extentAndInv.xy;
    float w=dot(introConst.cameraRight,float4(position,1));
    float ratio=distanceRt/max(length(position-introConst.cameraPosition.xyz),.001);
    float virtualW=w*(1+ratio)-introConst.cameraForward.w*ratio;
    if(w<=0 || virtualW<=.001)return surface;
    float2 xy=demoFramebufferUvToNdc(uv+surface)*(w*(1+ratio))-introConst.extentAndInv.zw*ratio;
    float2 reflected=demoNdcToFramebufferUv(xy/virtualW)-uv;
    return lerp(reflected,surface,smoothstep(.1,.5,rough));
}
#ifdef FRONTIER_METAL_PREVIEW
#include "intro/frontier_metal_filter.slang"
#endif
uint surfaceMeta(uint2 p){return surfaces.Load(1028u+4u*(p.x+p.y*sizePx().x));}
float primaryRoughness(uint2 p){
    if(flags()&8192u)return float(surfaceMeta(p)>>24)/255.;
    return baseRough[p].a;
}
IntroHit primaryHit(uint2 p){
    IntroHit h=(IntroHit)0;
    float z=zBuffer[p];
    h.hit=z>0.0001;
    h.position=unprojectRt(p,max(z,.0001));
    h.t=length(h.position-introConst.cameraPosition.xyz);
    if(!h.hit) return h;
    float4 a,b,emission;
    if(flags()&8192u){
        uint i=p.x+p.y*sizePx().x;
        uint4 v=surfaces.Load4(1028+4*sizePx().x*sizePx().y+16*i);
        uint meta=surfaceMeta(p);
        h.instance=meta&0xffffffu;
        a=float4(v.x&255,(v.x>>8)&255,(v.x>>16)&255,meta>>24)/255.;
        b=float4(float2(v.y&4095,(v.y>>12)&4095)/4095.,float(v.y>>24)/255.,0);
        float3 rgb=float3(v.z&511,(v.z>>9)&511,(v.z>>18)&511)*asfloat((103u+(v.z>>27))<<23);
        emission=float4(rgb,f16tof32(v.w>>16));
    }else{
        a=baseRough[p];b=normalMetal[p];emission=emissionBuffer[p];
    }
    float2 f=b.xy*2-1;
    float3 n=float3(f,1-abs(f.x)-abs(f.y));
    if(n.z<0) n.xy=(1-abs(n.yx))*float2(n.x>=0?1:-1,n.y>=0?1:-1);
    h.geoNormal=h.shadingNormal=normalize(n);
    h.albedo=saturate(a.rgb);
    h.roughness=clamp(a.a,.045,1.0);
    h.metallic=saturate(b.z);
    h.emissive=emission.xyz;
    h.transmission=saturate(emission.w);
    h.specularF0=-1;
    if(emission.w<0){
        uint q=f32tof16(-emission.w)-1024u;
        float3 f=float3(q&31u,(q>>5)&31u,q>>10)/float3(31,31,15);
        h.specularF0=f*f;
    }
    return h;
}
void factors(IntroHit h,float3 V,out float3 d,out float3 s){
#ifdef FRONTIER_METAL_PREVIEW
    d=h.albedo*(1-h.metallic);
    s=lerp(introF0(h),float3(1),pow(1-saturate(dot(h.shadingNormal,V)),5.0));
#else
    NRD_MaterialFactors(h.shadingNormal,V,h.albedo*(1-h.metallic),introF0(h),h.roughness,d,s);
#endif
    d=max(d,.001); s=max(s,.001);
}
struct LightSample {
    float3 L; float distance;
    float3 diff; float3 spec;
    float target; float conditionalPdf;
};
uint lights(){return 1u+uint(introConst.params2.x)+uint(introConst.params2.y)+uint(introConst.params3.y);}
LightSample evaluateLight(IntroHit h,float3 V,uint index,uint seed){
    LightSample a=(LightSample)0;
    float3 radiance=0;
    uint points=uint(introConst.params2.x), localCount=points+uint(introConst.params2.y);
    if(index==0){
        IntroRng sunRng; sunRng.state=seed;
        a.L=introSunDirection(introConst.params3.z,sunRng);
        a.distance=1e4;
        radiance=introConst.sunColor.xyz;
    }else if(index<=localCount){
        LightData l;
        if(index<=points) l=introPointLights[index-1]; else l=introSpotLights[index-1-points];
        float3 toLight=l.positionOrDirection-h.position;
        float r=length(toLight);
        if(r<.0001 || r>=l.range) return a;
        a.L=toLight/r; a.distance=r;
        radiance=introLocalRadiance(l,a.L,r);
    }else{
        IntroEmissiveLight e=introEmissiveLights[index-1-localCount];
        if(!e.meta.y) return a;
        IntroRng r; r.state=seed;
        uint tri=min(uint(introRngNext(r)*e.meta.y),e.meta.y-1u);
        float2 u=introRngNext2(r);
        float2 bary=sqrt(u.x)*float2(1-u.y,u.y);
        RTInstance inst=introInstances[e.meta.x];
        float3 x,y,z;emitterTriangle(inst,tri,x,y,z);
        float3 edge=y-x, edge2=z-x;
        float3 toLight=x+edge*bary.x+edge2*bary.y-h.position;
        a.distance=length(toLight);
        if(a.distance<.001) return a;
        a.L=toLight/a.distance;
        float area=.5*abs(dot(cross(edge,edge2),a.L));
        if(area<=1e-12f) return a;
        a.conditionalPdf=a.distance*a.distance/(area*float(e.meta.y));
        radiance=introEmitterRadiance(e,tri,bary)/a.conditionalPdf;
    }
    float alpha=introAlpha(h);
    if(index==0)alpha=max(alpha,introConst.params3.z);
    introLobes(h,introF0(h),V,a.L,alpha,a.diff,a.spec);

    a.diff*=radiance;
    a.spec*=radiance;
    a.target=luminanceRt(a.diff+a.spec);
    return a;
}
bool visibility(IntroHit h,LightSample a){
    if(a.target<=0) return false;
    countEvent(4);
    return introTraceVisibility(originOf(h),a.L,0.0001,max(.0002,a.distance-2*introConst.params1.y-.0005));
}
struct Reservoir {uint light; uint seed; float w; float m;};
Reservoir unpackR(uint4 a){
    Reservoir r;r.light=a.x;r.seed=a.y;r.w=asfloat(a.z);r.m=float(a.w&255u);return r;
}
uint4 packR(Reservoir r,uint identity){return uint4(r.light,r.seed,asuint(r.w),(identity<<8)|uint(r.m));}
uint packGuide(IntroHit h){
    uint3 n=uint3(saturate(h.shadingNormal*.5+.5)*255+.5);
    return n.x|(n.y<<8)|(n.z<<16)|(uint(h.roughness*15)<<24)|(uint(h.metallic*15)<<28);
}
bool compatible(IntroHit h,uint4 g){
    float3 n=float3(g.w&255u,(g.w>>8)&255u,(g.w>>16)&255u)/127.5-1;
    return dot(h.shadingNormal,n)>.95 && (packGuide(h)>>24)==(g.w>>24)
        && distance(asfloat(g.xyz),h.position)<max(.005,h.t*.025);
}
void mergeR(inout Reservoir dst,inout float sum,inout float selected,Reservoir source,
            IntroHit h,float3 V,inout IntroRng rng){
    if(source.m<=0 || source.light>=lights()) return;
    LightSample sampleLight=evaluateLight(h,V,source.light,source.seed);
    float weight=sampleLight.target*source.w*source.m;
    sum+=weight;
    dst.m+=source.m;
    if(weight>0 && introRngNext(rng)*sum<weight){
        dst.light=source.light; dst.seed=source.seed; selected=sampleLight.target;
    }
}
void normalizeR(inout Reservoir r,float sum,float target){
    r.w=target>0?sum/(target*max(r.m,1)):0;
    r.m=min(r.m,16);
}
// A 256-leaf power hierarchy. Large light sets share leaves and sample
// uniformly within the selected bucket. Internal nodes store flux centroids.
groupshared float4 tree[512];
uint treeOffset(){return sizePx().x*sizePx().y*((flags()&8u)?40u:32u);}
void makeTree(uint lane){
    uint count=lights()-1;
    uint points=uint(introConst.params2.x),localCount=points+uint(introConst.params2.y);
    for(uint i=lane;i<256;i+=64){
        float4 sum=0;
        for(uint j=i;j<count;j+=256){
            float3 x;
            float power;
            if(j<localCount){
                LightData l;
                if(j<points)l=introPointLights[j];else l=introSpotLights[j-points];
                x=l.positionOrDirection;
                power=luminanceRt(l.color)*l.intensity;
            }else{
                IntroEmissiveLight e=introEmissiveLights[j-localCount];
                if(!e.meta.y)continue;
                float3 a,b,c;
                emitterTriangle(introInstances[e.meta.x],0,a,b,c);
                x=(a+b+c)/3;
                power=luminanceRt(e.emissive.rgb)*length(cross(a-b,c-b))*1.570796*e.meta.y;
            }
            sum+=float4(x,1)*clamp(power,.00001,1e12);
        }
        tree[256+i]=sum;
    }
    for(uint step=128;step>0;step>>=1){
        GroupMemoryBarrierWithGroupSync();
        for(uint i=lane;i<step;i+=64){
            uint index=step+i;
            tree[index]=tree[2*index]+tree[2*index+1];
        }
    }
    GroupMemoryBarrierWithGroupSync();
    for(uint i=lane;i<512;i+=64)if(i>0){
        float4 node=tree[i];
        candidates.Store4(treeOffset()+16*i,asuint(float4(node.xyz/max(node.w,1e-10),node.w)));
    }
}
float importanceAt(uint i,float3 p){
    float4 node=asfloat(candidates.Load4(treeOffset()+16*i));
    float3 d=node.xyz-p;
    return node.w/max(dot(d,d),.01);
}
uint selectLight(float3 p,float u,out float invPdf){
    uint n=lights()-1;
    if(!n){invPdf=1;return 0;}
    if(!(flags()&1024u)){invPdf=float(n);return 1+min(uint(u*n),n-1);}
    float pdf=1;
    uint i=1;
    // Leave support for emitters whose first triangle is unrepresentative.
    [loop]while(i<256){
        float a=importanceAt(i*2,p),b=importanceAt(i*2+1,p);
        float left=b<=0?1:(a<=0?0:lerp(.5,a/(a+b),.85));
        bool takeLeft=left>=1 || u<left;
        float prob=takeLeft?left:1-left;
        u=clamp((takeLeft?u:u-left)/prob,0,.99999994);
        pdf*=prob;
        i=i*2+(takeLeft?0u:1u);
    }
    uint bucket=i-256;
    uint k=1+(n-1-bucket)/256;
    invPdf=float(k)/max(pdf,1e-12);
    return 1+bucket+256*min(k-1,uint(u*k));
}
Reservoir generateR(uint2 p,IntroHit h,float3 V,inout IntroRng rng){
    Reservoir dst=(Reservoir)0;
    float sum=0,selected=0;
    uint start=lights()>1u?1u:0u;
    uint n=lights()-start;
    uint samples=(flags()&1u)?min(n*2u,8u):1u;
    for(uint i=0;i<samples;++i){
        Reservoir r;
        r.light=selectLight(h.position,introRngNext(rng),r.w);r.seed=rng.state; introRngNext(rng);
        r.m=1;
        mergeR(dst,sum,selected,r,h,V,rng);
        countEvent(0);
    }
    if((flags()&1u) && introConst.params3.x>0){
        int2 q=int2(floor(float2(p)+.5-motionBuffer[p]*sizePx()));
        bool valid=false;
        if(all(q>=0) && all(q<int2(sizePx()))){
            uint o=offsetOf(uint2(q));
            Reservoir old=unpackR(history.Load4(o));
            if(old.m>0 && (history.Load(o+12)>>8)==h.instance && compatible(h,history.Load4(o+16))){
                mergeR(dst,sum,selected,old,h,V,rng);
                valid=true;
            }
        }
        countEvent(valid?2u:3u);
    }
    normalizeR(dst,sum,selected);
    if(dst.w>0) countEvent(1);
    return dst;
}
Reservoir spatialR(uint2 p,IntroHit h,float3 V,inout IntroRng rng){
    Reservoir dst=unpackR(candidates.Load4(offsetOf(p)));
    if(!(flags()&1u))return dst;
    float sum=0,sel=0;
    Reservoir center=dst;
    dst=(Reservoir)0;
    mergeR(dst,sum,sel,center,h,V,rng);
    for(uint i=0;i<4;++i){
        int2 q=int2(p)+int2(floor(introRngNext2(rng)*9))-4;
        if(any(q<0)||any(q>=int2(sizePx()))||all(q==int2(p)))continue;
        uint o=offsetOf(uint2(q));
        if((candidates.Load(o+12)>>8)==h.instance && compatible(h,candidates.Load4(o+16))){
            Reservoir neighbor=unpackR(candidates.Load4(o));
            mergeR(dst,sum,sel,neighbor,h,V,rng);
        }
    }
    normalizeR(dst,sum,sel);
    return dst;
}

// Two generations, 256K entries each. Each record has a 32-bit tag and
// RGB9E5 payload and coarse world position. Readers never touch the generation being built.
static const uint cacheSlots=262144u;
uint packRadiance(float3 c){
    c=clamp(c,0,65408);
    float peak=max(c.x,max(c.y,c.z));
    uint e=uint(clamp(int(asuint(peak)>>23)-111,0,31));
    float scale=asfloat((151u-e)<<23);
    if(peak*scale>=511.5 && e<31){e++;scale*=.5;}
    uint3 m=uint3(c*scale+.5);
    return m.x|(m.y<<9)|(m.z<<18)|(e<<27);
}
float3 unpackRadiance(uint v){
    return float3(v&511u,(v>>9)&511u,(v>>18)&511u)*asfloat((103u+(v>>27))<<23);
}
bool cacheValid(){return introConst.params3.x>0 && (flags()&16u)==0;}
// High residuals refresh twice as often. A stable cell lives at most eight
// frames without an update, even if it is never sampled again.
bool refreshing(uint slot,uint confidence){
    uint mask=confidence>=4 ? 7u : confidence==0 ? 1u : 3u;
    return ((slot+uint(introConst.params0.y))&mask)==0;
}

uint cacheAddress(uint slot,uint previous){
    uint base=sizePx().x*sizePx().y*((flags()&8u)?40u:32u);
    return base+16u*(slot+cacheSlots*((uint(introConst.params0.y)^previous)&1u));
}
uint scrambleCell(uint v){
    v^=v>>16; v*=0x7feb352du; v^=v>>15; v*=0x846ca68bu; return v^(v>>16);
}
uint cellKey(IntroHit h,float3 V){
    // World-space cells with discrete distance bands. Keep the level in
    // the tag so a camera crossing a band cannot alias another position.
    float3 delta=h.position-introConst.cameraPosition.xyz;
    float d2=dot(delta,delta);
    uint level=d2>256 ? 2u : (d2>36 ? 1u : 0u);
    uint3 grid=asuint(int3(floor(h.position*float(4u>>level))));
    uint3 tint=uint3(saturate(h.albedo)*7);
    uint material=(level<<24)|tint.x|(tint.y<<4)|(tint.z<<8)|(uint(saturate(dot(h.shadingNormal,V))*4)<<12);
    // Mixed metal/diffuse surfaces also separate outgoing directions.
    if(h.metallic>.05){
        uint3 direction=uint3(saturate(.5+.5*V)*2.99);
        material|=(direction.x|(direction.y<<2)|(direction.z<<4))<<16;
    }
    uint normal=packGuide(h)&0xffe0e0e0u;
    return max(1u,scrambleCell(grid.x*73856093u^grid.y*19349663u^grid.z*83492791u^
        scrambleCell(h.instance+0x632be59bu)^scrambleCell(normal)^scrambleCell(material)));
}
// Half-unit bins cover [-256,256). Unrepresentable positions are always
// invalidated by a local edit. The bounds already include a two-unit halo.
uint encodeCellLocation(float3 x){
    float3 p=floor(x*2)+512;
    if(any(p<0)||any(p>=1024))return 0xffffffffu;
    uint3 v=uint3(p);
    return v.x|(v.y<<10)|(v.z<<20);
}
uint4 previousCell(uint slot){
    if(!cacheValid() && !(flags()&16384u))return 0;
    uint4 cell=history.Load4(cacheAddress(slot,1));
    if((flags()&16384u) && cell.x){
        uint v=cell.z;
        float3 lo=(float3(v&1023,(v>>10)&1023,(v>>20)&1023)-512)*.5;
        if(v==0xffffffffu || (all(lo<=previousInstances[5].xyz) &&
            all(lo+.5>=previousInstances[4].xyz)))return 0;
    }
    return cell;
}
void publishCell(uint key,float3 value,uint location,uint confidence){
    uint addr=cacheAddress(key&(cacheSlots-1u),0);
    uint old;
    history.InterlockedCompareExchange(addr,0u,key,old);
    if(old==0u)history.Store3(addr+4,uint3(packRadiance(value),location,confidence));
}

// Each lobe tracks E[log(1+Y)] and its second moment in a pair of halves.
// Candidates snapshot reprojected values before the direct pass overwrites history.
uint momentsAt(uint2 p){return 32u*sizePx().x*sizePx().y+offsetOf(p)/4u;}
void reprojectMoments(uint2 p,IntroHit h){
    uint2 moments=uint2(0xffffffffu);
    if(h.hit && introConst.params3.x>0){
        int2 q=int2(floor(float2(p)+.5-motionBuffer[p]*sizePx()));
        if(all(q>=0) && all(q<int2(sizePx()))){
            uint4 guide=history.Load4(offsetOf(uint2(q))+16);
            if(guide.w!=0 && (history.Load(offsetOf(uint2(q))+12)>>8)==h.instance && compatible(h,guide)){
                moments=history.Load2(momentsAt(uint2(q)));
                // The last submitted specular AOV is still intact in this stage.
                if((flags()&64u)!=0 && h.roughness<.5){
                    float2 mv=reflectionMotion(p,h.position,h.roughness,specularGI[q].w,-motionBuffer[p]);
                    int2 r=int2(floor(float2(p)+.5+mv*sizePx()));
                    if(any(r!=q)){
                        moments.y=0xffffffffu;
                        if(all(r>=0) && all(r<int2(sizePx()))){
                            uint4 g=history.Load4(offsetOf(uint2(r))+16);
                            float3 n=float3(g.w&255u,(g.w>>8)&255u,(g.w>>16)&255u)/127.5-1;
                            if(dot(n,h.shadingNormal)>.97 && (g.w>>24)==(guide.w>>24) &&
                               abs(dot(asfloat(g.xyz)-h.position,h.geoNormal))<max(.005,h.t*.01))
                                moments.y=history.Load(momentsAt(uint2(r))+4);
                        }
                    }
                }
            }
        }
        if(moments.x==0xffffffffu)countEvent(14);
    }
    candidates.Store2(momentsAt(p),moments);
}
float2 readMoments(uint2 p,bool spec){
    uint raw=candidates.Load(momentsAt(p)+(spec?4:0));
    return raw==0xffffffffu ? float2(-1) : float2(f16tof32(raw&65535u),f16tof32(raw>>16));
}
uint scheduleRays(uint2 p,float roughness,bool spec,inout IntroRng rng,out float2 moments){
    uint cap=uint(introConst.params2.z);
    moments=-1;
    if(!(flags()&8u))return cap;
    moments=readMoments(p,spec);
    float priority=1;
    if(moments.x>=0){
        float sigma=sqrt(max(0.,moments.y-moments.x*moments.x));
        float movement=length(motionGuide[p].xy*sizePx());
        priority=saturate(2*sigma/(.1+moments.x)+movement*.12+(spec?.35*(1-roughness):0));
    }
    float target=lerp(1.,max(1.,float(cap)*introConst.params3.w),priority);
    uint samples=uint(floor(target));
    if(frac(target)>0){if(introRngNext(rng)<frac(target))samples++;}
    if(samples<cap)countEvent(13);
    return clamp(samples,1u,cap);
}
void storeMoments(uint2 p,bool spec,float2 old,float3 signal){
    float y=log2(1+clamp(luminanceRt(signal),0,65504));
    float2 m=float2(y,y*y);
    if(old.x>=0)m=lerp(old,m,.2);
    history.Store(momentsAt(p)+(spec?4:0),f32tof16(m.x)|(f32tof16(m.y)<<16));
}

float4 previousTransform(uint index,float3 p){
    uint base=index*4;
    return previousInstances[base]*p.x+previousInstances[base+1]*p.y+
           previousInstances[base+2]*p.z+previousInstances[base+3];
}
// Use the exact triangle and barycentrics selected by traversal. Reflect
// only the displacement, preserving the original pixel despite GGX jitter.
float3 reflectedDisplacement(IntroHit hit,float3 N){
    RTInstance inst=introInstances[hit.instance];
    uint3 ids=introIndexArena.Load3(inst.geometry.y+12u*hit.primitive);
    float3 weights=float3(1-hit.hitBary.x-hit.hitBary.y,hit.hitBary);
    float3 local=0;
    [unroll]for(uint j=0;j<3;j++){
        uint address=inst.geometry.x+ids[j]*inst.geometry.z;
        float3 v=asfloat(introVertexArena.Load3(address));
        if((flags()&256u)!=0){
            float4 aux=asfloat(introVertexArena.Load4(address+32));
            if(aux.w==-4.)v=aux.xyz;
        }
        local+=weights[j]*v;
    }
    return reflect(previousTransform(hit.instance+2u,local).xyz-hit.position,N);
}

// A reservoir holds one multi-bounce suffix and its first reconnection
// vertex. The stored flux excludes the prefix and local BSDF. Reconnection changes
// solid angle, so include the geometry Jacobian in both RGB and target.
struct PathSample {
    float3 x;
    uint normal;
    float3 flux;
    // The prefix is freshly traced. Only the connection and suffix survive
    // across frames, so the persistent record remains 48 bytes.
    uint depth;
    float3 prefix, throughput, view;
    IntroHit anchor;
};
uint reuseLobes(){return max((flags()>>11)&3u,(flags()>>15)&1u);}
uint pathBase(){return sizePx().x*sizePx().y*((flags()&8u)?40u:32u)+((flags()&4u)?cacheSlots*32u:0u);}
uint pathOffset(uint2 p,bool spec,uint previous){
    uint gen=(uint(introConst.params0.y)^previous)&1u;
    return pathBase()+48*((gen+(spec?2u:0u))*sizePx().x*sizePx().y+p.y*sizePx().x+p.x);
}
float3 reusePath(uint2 p,IntroHit h,float3 V,bool spec,PathSample samplePath,float3 fresh,inout IntroRng rng){
    countEvent(16);
    uint outAddr=pathOffset(p,spec,0);
    if(samplePath.normal==0 || h.transmission>0 || (spec && h.roughness<.45)){
        history.Store4(outAddr+32,uint4(0));
        return fresh;
    }
    countEvent(17);
    uint identity=h.instance | (samplePath.depth<<28);
    if(samplePath.depth)countEvent(28);
    PathSample selected=samplePath;
    float3 color=fresh;
    float target=max(luminanceRt(fresh),1e-8);
    float sum=target;
    float count=1;
    int2 prev=int2(floor(float2(p)+.5+motionGuide[p].xy*sizePx()));
    if(cacheValid() && (flags()&6144u)){
        for(uint j=0;j<3;++j){
            int2 q=prev;
            if(j)q+=int2(floor(introRngNext2(rng)*7))-3;
            if(any(q<0)||any(q>=int2(sizePx())) || (j && all(q==prev)))continue;
            uint addr=pathOffset(uint2(q),spec,1);
            uint4 meta=history.Load4(addr+32);
            if(meta.w==0 || meta.z!=identity || !compatible(h,history.Load4(addr)))continue;
            countEvent(18);
            uint4 hit=history.Load4(addr+16);
            float3 x=asfloat(hit.xyz);
            float3 normal=float3(hit.w&255,(hit.w>>8)&255,(hit.w>>16)&255)/127.5-1;
            float3 old=x-asfloat(history.Load3(addr));
            float3 delta=x-h.position;
            float d=length(delta),d0=length(old);
            if(min(d,d0)<.01 || d>introConst.params1.x)continue;
            float3 L=delta/d;
            float cosine=-dot(L,normal),prior=-dot(old/d0,normal);
            if(min(cosine,prior)<.08 || dot(L,old/d0)<(spec?.997:.985))continue;
            float J=cosine*d0*d0/(prior*d*d);
            if(J<.65 || J>1.54)continue;
            float3 diff,gloss;
            introLobes(h,introF0(h),V,L,introAlpha(h),diff,gloss);
            float3 flux=unpackRadiance(meta.x)*J;
            float3 c=flux*(samplePath.depth ? diff+gloss : (spec?gloss:diff));
            float t=luminanceRt(c);
            if(t<=0 || !isfinite(t))continue;
            // Limit correlated history, especially shifted glossy paths.
            float m=min(float(meta.w),j || spec ? 1. : 2.);
            float weight=t*asfloat(meta.y)*m;
            if(weight<=0 || !isfinite(weight))continue;
            if(!introTraceVisibility(originOf(h),L,.0001,d-max(.002,2*introConst.params1.y)))continue;
            countEvent(19);
            count+=m;
            sum+=weight;
            if(introRngNext(rng)*sum<weight){
                countEvent(spec?21:20);
                if(samplePath.depth)countEvent(29);
                selected.x=x;selected.normal=hit.w;selected.flux=flux;
                color=c;target=t;
            }
        }
    }
    float w=sum/(count*target);
    history.Store4(outAddr,uint4(asuint(h.position),packGuide(h)));
    history.Store4(outAddr+16,uint4(asuint(selected.x),selected.normal));
    history.Store4(outAddr+32,uint4(packRadiance(selected.flux),asuint(w),identity,uint(count)));
    return color*w;
}
// Use the previous visible suffix as a proposal only. Draw from a normalized
// cosine-power distribution and evaluate BOTH PDFs for either sampling branch.
// The BSDF proposal retains support even when the guide is occluded or stale.
float3 proposeDirection(uint2 p,IntroHit h,float3 V,bool glossy,bool first,
                        inout IntroRng rng,out float mixWeight,out float guidePdf){
    mixWeight=0;
    guidePdf=0;
    float2 u=introRngNext2(rng);
    float3 L=introLobeDirection(h,V,glossy,u);
    if(!first || glossy || !(flags()&32768u) || !cacheValid() || h.transmission>0)return L;
    int2 q=int2(floor(float2(p)+.5+motionGuide[p].xy*sizePx()));
    if(any(q<0)||any(q>=int2(sizePx())))return L;
    uint at=pathOffset(uint2(q),false,1);
    uint4 meta=history.Load4(at+32);
    if(!meta.w || meta.z!=h.instance || !compatible(h,history.Load4(at)))return L;
    float3 delta=asfloat(history.Load3(at+16))-h.position;
    if(dot(delta,delta)<.0001)return L;
    float3 axis=normalize(delta);
    float energy=luminanceRt(unpackRadiance(meta.x));
    if(energy<.001 || dot(axis,h.shadingNormal)<.25)return L;
    mixWeight=.2*energy/(energy+.1);
    if(introRngNext(rng)<mixWeight){
        if(introConst.params0.x!=9)countEvent(25);
        float3 T,B;
        introBranchlessONB(axis,T,B);
        float z=pow(u.x,1./9.);
        float phi=2*kIntroPi*u.y;
        L=z*axis+sqrt(saturate(1-z*z))*(cos(phi)*T+sin(phi)*B);
    }
    guidePdf=(9./(2*kIntroPi))*pow(saturate(dot(axis,L)),8.);
    return L;
}

// Direct lighting has consumed all DI candidates. Reuse its 32-byte slot
// for a lossless intersection payload, keeping moments in their own region.
void enqueueIntersection(uint2 p,bool spec,IntroRng rng){
    IntroHit h=primaryHit(p);
    float3 V=normalize(introConst.cameraPosition.xyz-h.position);
    bool transmit=!spec && h.transmission>0 && introRngNext(rng)<h.transmission;
    float mixWeight,guidePdf;
    float3 L=transmit?-V:proposeDirection(p,h,V,spec,true,rng,mixWeight,guidePdf);
    if(!transmit && (dot(L,h.shadingNormal)<=0 || dot(L,h.geoNormal)<=0)){
        candidates.Store(offsetOf(p),0xffffffffu);
        return;
    }
    float3 origin=transmit?introOffsetRay(h.position,L):originOf(h);
    FrontierIntersection hit=traceIntersection(origin,L);
    uint at=offsetOf(p);
    candidates.Store4(at,uint4(hit.instance,hit.primitive,asuint(hit.t),asuint(hit.bary.x)));
    candidates.Store(at+16,asuint(hit.bary.y));
    countEvent(26);
}
IntroHit dequeueIntersection(uint2 p,float3 origin,float3 L){
    uint at=offsetOf(p);
    uint4 data=candidates.Load4(at);
    FrontierIntersection hit;
    hit.instance=data.x;hit.primitive=data.y;
    hit.t=asfloat(data.z);
    hit.bary=asfloat(uint2(data.w,candidates.Load(at+16)));
    return shadeIntersection(hit,origin,L,1);
}

float3 traceLobe(uint2 p,bool split,IntroHit primary,float3 V,bool spec,inout IntroRng rng,out float firstDistance,out float3 areaDirect,out float3 displacement,out PathSample path){
    path=(PathSample)0;
    displacement=0;
    areaDirect=0;
    float3 result=0,weight=1;
    uint writeKey=0,writeLocation=0,confidence=0;
    float3 prefix=0,prefixWeight=1,oldRadiance=0;
    bool blendCache=false;
    firstDistance=introConst.params1.x;
    IntroHit h=primary;
    float previousPdf=0;
    const uint start=lights()>1u?1u:0u;
    const uint n=lights()-start;
    for(uint depth=0;depth<uint(introConst.params2.w);++depth){
        float3 N=h.shadingNormal;
        float3 F0=introF0(h);
        float alpha=introAlpha(h);
        float energy;
        float probability=introSpecProbability(h,V,F0,energy);
        if(energy<=1e-6f)break;
        // Only the first event is stratified by NRD lobe. All later events
        // use the same diffuse/GGX mixture and solid-angle PDF as reference PT.
        bool chooseSpec=spec;
        if(depth==0) probability=spec?1.0f:0.0f;
        else chooseSpec=introRngNext(rng)<probability;
        // A thin pane transmits along the incoming ray. Keep its GGX
        // reflection in the specular channel and split the diffuse lobe.
        bool transmit=!chooseSpec && h.transmission>0 && introRngNext(rng)<h.transmission;
        float mixWeight=0,guidePdf=0;
        float3 L=transmit?-V:proposeDirection(p,h,V,chooseSpec,depth==0,rng,mixWeight,guidePdf);
        if(mixWeight>0)countEvent(24);
        SurfaceSample event=sampleSurface(h,V,F0,probability,chooseSpec,depth==0,transmit,L,guidePdf,mixWeight);
        previousPdf=event.pdf;
        float3 incomingWeight=weight;
        weight*=event.weight;
        if(!any(weight>0))break;
        countEvent(spec?7u:5u);
        float3 origin=transmit?introOffsetRay(h.position,L):originOf(h);
        IntroHit hit;
        if(split && depth==0)hit=dequeueIntersection(p,origin,L);
        else hit=introTraceClosest(origin,L,depth+1);
        if(!hit.hit){result+=weight*introEnvironmentRadiance(L);break;}
        countEvent(spec?8u:6u);
        if(transmit) result+=weight*hit.emissive;
        // A sharp primary cannot be shifted reliably. In PT mode trace its
        // prefix explicitly until an eligible pair of rough vertices exists.
        bool canConnect=depth==0 ? (!spec || primary.roughness>=.45) :
            ((flags()&4096u)!=0 && h.roughness>=.45 && h.metallic<=.5);
        if(path.normal==0 && canConnect && reuseLobes()>0 && !transmit && h.transmission==0 &&
           hit.transmission==0 && hit.roughness>.45 && hit.metallic<=.5 && luminanceRt(hit.emissive)<=0){
            path.depth=depth;
            path.anchor=h;
            path.view=V;
            path.prefix=writeKey ? prefix+prefixWeight*result : result;
            path.throughput=writeKey ? prefixWeight*incomingWeight : incomingWeight;
            path.x=hit.position;
            path.normal=packGuide(hit);
            float3 d,g;
            introLobes(h,F0,V,L,alpha,d,g);
            path.flux=1/max(depth ? d+g : (spec?g:d),1e-6);
        }
        if(depth==0){
            firstDistance=hit.t;
            if(spec && (flags()&128u)!=0 && primary.roughness<.5)
                displacement=reflectedDisplacement(hit,primary.shadingNormal);
            if(spec)areaDirect=weight*hit.emissive;
        }else if(!transmit && any(hit.emissive>0)){
            float lightPdf=hitLightPdf(hit,L,uint(introConst.params3.y),1.0f/float(n));
            result+=weight*hit.emissive*powerWeight(previousPdf,lightPdf);
        }
        V=-L; h=hit;
        // Sample the directional light separately so a sunlit hit does
        // not depend on drawing one particular index among hundreds.
        if(start && any(introConst.sunColor.xyz>0)){
            LightSample sun=evaluateLight(h,V,0,rng.state);
            introRngNext(rng);
            if(visibility(h,sun))result+=weight*(sun.diff+sun.spec);
        }
        uint id=start+min(uint(introRngNext(rng)*n),n-1u);
        LightSample a=evaluateLight(h,V,id,rng.state);
        introRngNext(rng);
        if(visibility(h,a)){
            float mis=1;
            if(a.conditionalPdf>0 && depth+1u<uint(introConst.params2.w)){
                float nextEnergy;
                float nextProbability=introSpecProbability(h,V,introF0(h),nextEnergy);
                float pdf=surfacePdf(h,V,a.L,introAlpha(h),nextProbability);
                mis=powerWeight(a.conditionalPdf/float(n),pdf);
            }
            result+=weight*(a.diff+a.spec)*(float(n)*mis);
        }
        // Exclude first-hit direct lighting, emission and the primary BSDF from
        // the cached suffix. Never share a glossy or transmissive vertex.
        if(depth==0 && (flags()&4u) && introConst.params2.w>1 && !transmit &&
           h.roughness>=.65 && h.metallic<=.5 && h.transmission==0 && dot(h.shadingNormal,V)>.35){
            countEvent(11);
            uint key=cellKey(h,V);
            uint slot=key&(cacheSlots-1u);
            uint4 cell=previousCell(slot);
            bool refresh=refreshing(slot,cell.w);
            if(cell.x==key && !refresh){
                if(cell.w>=4)countEvent(27);
                countEvent(10);
                return result+weight*unpackRadiance(cell.y);
            }
            // An occupied, non-refreshing slot was copied in the prepare
            // pass. A hash collision needs tracing but no atomic attempt.
            if(cell.x==0 || refresh){
                writeKey=key;writeLocation=encodeCellLocation(h.position);
                blendCache=cell.x==key;confidence=blendCache?cell.w:0;
                oldRadiance=unpackRadiance(cell.y);
                countEvent(12);
                prefix=result;prefixWeight=weight;
                result=0;weight=1;
            }
        }
    }
    if(writeKey!=0){
        float3 value=result;
        if(blendCache){
            float error=luminanceRt(abs(result-oldRadiance))/(.03+luminanceRt(result+oldRadiance));
            confidence=error<.2 ? min(confidence+1u,8u) : error>.6 ? 0u : 1u;
            value=lerp(oldRadiance,result,confidence==0?.5:1./float(2+confidence));
        }
        publishCell(writeKey,value,writeLocation,confidence);
        return prefix+prefixWeight*result;
    }
    return result;
}

// Two ended work list. One-sample pixels grow from the front, more
// expensive pixels from the back. Reserve contiguous runs per 8x8 tile.
// The low 28 bits cover the maximum 16384^2 render extent. Preserve RNG
// advancement so changing the execution order does not change the estimator.
groupshared uint binCount[3];
groupshared uint binBase[3];
void buildRayQueue(uint2 p,uint2 local,bool valid,bool spec){
    if(all(local==0)){binCount[0]=0;binCount[1]=0;binCount[2]=0;}
    GroupMemoryBarrierWithGroupSync();
    uint offset=0,bin=0,item=0;
    if(valid){
        uint samples=1;
        IntroRng rng;
        introRngInit(rng,p,uint(introConst.params0.y),(spec?3u:5u)*117u);
        uint seed=rng.state;
        if(zBuffer[p]>.0001){
            float2 unused;
            samples=scheduleRays(p,clamp(primaryRoughness(p),.045,1.),spec,rng,unused);
            if(flags()&65536u)enqueueIntersection(p,spec,rng);
        }
        bin=samples>1?1u:0u;
        if(!spec && zBuffer[p]>.0001 && primaryHit(p).transmission>0){
            bin=2;countEvent(23);
        }
        InterlockedAdd(binCount[bin],1u,offset);
        item=(p.x+p.y*sizePx().x)|((samples-1u)<<28)|(rng.state!=seed?0x80000000u:0u);
    }
    GroupMemoryBarrierWithGroupSync();
    if(local.y==0 && local.x<3 && binCount[local.x]>0){
        uint base;
        tiles.InterlockedAdd(local.x==2?24u:(spec?8u:0u)+local.x*4u,binCount[local.x],base);
        if(local.x==2){
            // The second dispatch dimension covers oversized framebuffers.
            uint rows=(sizePx().x*sizePx().y+4194239u)/4194240u;
            uint groups=(base+binCount[2]+64*rows-1)/(64*rows);
            uint old;
            arguments.InterlockedMax(0,groups,old);
        }
        binBase[local.x]=base;
    }
    GroupMemoryBarrierWithGroupSync();
    if(valid){
        uint i=binBase[bin]+offset;
        if(bin==1)i=sizePx().x*sizePx().y-1u-i;
        if(bin==2)i+=sizePx().x*sizePx().y;
        tiles.Store(32u+4u*i,item);
    }
}
// Portable temporal resolve for denoisers without a reconstruction output.
// Two FP16 RGB+depth generations follow the per-pixel and world histories.
void resolveTemporal(uint2 p){
    uint2 dst=uint2(introConst.params2.xy);
    if(any(p>=dst))return;
    float2 uv=(float2(p)+.5)/dst;
    float2 samplePos=uv*sizePx()-.5+introConst.params2.zw;
    int2 center=int2(floor(samplePos+.5)),hi=int2(sizePx())-1;
    float3 sum=0,lo=65504,mx=0;
    float total=0;
    float nearest=-1;
    int2 closest=clamp(center,0,hi);
    [unroll]for(int y=-1;y<=1;++y)[unroll]for(int x=-1;x<=1;++x){
        int2 q=clamp(center+int2(x,y),0,hi);
        float3 c=clamp(hdr[q].rgb,0,65504);
        lo=min(lo,c);mx=max(mx,c);
        float2 delta=float2(center+int2(x,y))-samplePos;
        float w=exp2(-3.5*dot(delta,delta));
        total+=w;sum+=w*c;
        float z=zBuffer[q];
        if(z>nearest){nearest=z;closest=q;}
    }
    float3 color=sum/total;
    uint base=pathBase()+96u*sizePx().x*sizePx().y*reuseLobes();
    uint generation=uint(introConst.params0.y)&1u;
    uint stride=dst.x*dst.y*8u;
    // The denoiser's guide can follow a secondary reflection. Reproject
    // the composite with the visible surface's unjittered motion instead.
    float2 velocity=-motionBuffer[closest];
    float2 prev=(uv+velocity)*dst-.5;
    if(introConst.params3.x>0 && all(prev>=0) && all(prev<float2(dst)-1)){
        uint2 corner=uint2(prev);
        float3 old=0;
        float confidence=0;
        [unroll]for(uint i=0;i<4;++i){
            uint2 q=corner+uint2(i&1,i>>1);
            uint2 raw=history.Load2(base+(1-generation)*stride+8*(q.x+q.y*dst.x));
            float2 w=1-abs(float2(q)-prev);
            float z=f16tof32(raw.y>>16);
            float k=abs(z-nearest)<max(.00001,.04*nearest)?w.x*w.y:0;
            old+=k*float3(f16tof32(raw.x&65535),f16tof32(raw.x>>16),f16tof32(raw.y&65535));
            confidence+=k;
        }
        if(confidence>.01)color=lerp(color,clamp(old/confidence,lo,mx),
            confidence*lerp(.88,.5,saturate(length(velocity*dst)/10)));
    }
    history.Store2(base+generation*stride+8*(p.x+p.y*dst.x),
        uint2(f32tof16(color.x)|(f32tof16(color.y)<<16),f32tof16(color.z)|(f32tof16(nearest)<<16)));
    directDiff[p]=float4(color,1);
}
groupshared uint activeTile;
[shader("compute")]
[numthreads(8,8,1)]
void frontierHybridMain(uint3 tid:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID){
    uint stage=uint(introConst.params0.x);
    uint2 p=tid.xy;
    if(stage==10){resolveTemporal(p);return;}
    if(stage==11){makeTree(local.y*8+local.x);return;}
    if(stage==0){
        if((flags()&4u)!=0){
            uint slot=group.x*64u+local.y*8u+local.x;
            uint4 cell=previousCell(slot);
            if(refreshing(slot,cell.w))cell=0;
            history.Store4(cacheAddress(slot,0),cell);
        }
        if(all(p==0)){
            bool adaptiveQueue=(flags()&32u)!=0;
            if(adaptiveQueue){tiles.Store4(0,uint4(0));tiles.Store4(16,uint4(0));}
            arguments.Store3(0,uint3(0,adaptiveQueue?(sizePx().x*sizePx().y+4194239u)/4194240u:1u,1));
            for(uint j=0;j<32;++j)metrics.Store(4*j,0);
        }
        return;
    }
    bool queued=(flags()&32u)!=0;
    if(queued && (stage==9 || stage==6)){
        buildRayQueue(p,local.xy,all(p<sizePx()),stage==6);
        return;
    }
    uint job=0;
    if(queued && (stage==2 || stage==3 || stage==5 || stage==12)){
        uint n=sizePx().x*sizePx().y;
        uint slot=p.y*sizePx().x+p.x;
        if(stage==12){
            uint rows=(n+4194239u)/4194240u;
            slot=(group.x*rows+group.y)*64+local.y*8+local.x;
            if(slot>=tiles.Load(24))return;
            slot+=n;
            stage=5;
        }else{
            if(any(p>=sizePx()))return;
            // Transmission pixels occupy neither diffuse queue.
            if(stage==5 && slot>=tiles.Load(0) && slot<n-tiles.Load(4))return;
        }
        job=tiles.Load(32u+4u*slot);
        uint index=job&0x0fffffffu;
        p=uint2(index%sizePx().x,index/sizePx().x);
    }else if(stage==3 && (flags()&2u)){
        uint idx=tiles.Load(group.x*4);
        uint pitch=(sizePx().x+7)/8;
        p=uint2(idx%pitch,idx/pitch)*8u+local.xy;
    }
    bool valid=all(p<sizePx());
    if(stage==6){
        if(all(local.xy==0))activeTile=0;
        GroupMemoryBarrierWithGroupSync();
        if(valid){
            if(zBuffer[p]>.0001) InterlockedOr(activeTile,1u);
            specularGI[p]=0;
            specularInput[p]=0;
        }
        GroupMemoryBarrierWithGroupSync();
        if(all(local.xy==0) && activeTile){
            uint at;
            arguments.InterlockedAdd(0,1,at);
            tiles.Store(4*at,group.x+group.y*((sizePx().x+7)/8));
            countEvent(9);
        }
        return;
    }
    if(!valid)return;
#ifdef FRONTIER_METAL_PREVIEW
    if(stage==7){filterMetal(p);return;}
#endif
    IntroHit h=primaryHit(p);
    float3 V=normalize(introConst.cameraPosition.xyz-h.position);
    // Legacy rt_view uses 0..16. Raw AOVs never read the denoised signals.
    const uint channel=uint(max(0.0, introConst.params0.w-16.0));
#ifdef FRONTIER_METAL_FX
    // MetalFX consumes scene-linear color and separate material guides.
    // Alias the REBLUR signals only after all secondary rays have finished.
    if(stage==8){
        float3 d=directDiff[p].rgb+diffuseGI[p].rgb;
        float3 s=directSpec[p].rgb+specularGI[p].rgb;
        uint view=uint(introConst.params0.w);
        float3 color=view==12?d:view==13?s:d+s+h.emissive;
        if(!h.hit) color=view==0?introEnvironmentRadiance(-V):float3(0);
        filteredSpecular[p]=float4(clamp(color,0,65504.0),1);
        diffuseInput[p]=float4(h.albedo*(1-h.metallic)*(1-h.transmission),1);
        specularInput[p]=float4(h.hit?introF0(h):float3(0),1);
        normalGuide[p]=float4(h.hit?h.shadingNormal:float3(0,0,1),1);
        viewZ[p]=h.hit?h.roughness:1;
        // MetalFX expects scene-space length. Keep surface velocity separate.
        specularDistance[p]=h.hit && view!=12 ? min(specularGI[p].w,introConst.params1.x) : 0;
        return;
    }
#endif
    IntroRng rng; introRngInit(rng,p,uint(introConst.params0.y),stage*117u);
    uint o=offsetOf(p);
    if(stage==1){
        if(!h.hit){
            if(reuseLobes()>0)history.Store4(pathOffset(p,false,0)+32,uint4(0));
            if(reuseLobes()>1)history.Store4(pathOffset(p,true,0)+32,uint4(0));
        }
        Reservoir r=(Reservoir)0;
        if(flags()&8u)reprojectMoments(p,h);
        if(h.hit && normalMetal[p].w<0 && any(abs(motionBuffer[p])>1e-6))countEvent(15);
        if(h.hit) r=generateR(p,h,V,rng);
        if(queued){
            // Shadow work first, then surfaces that only need guide clears.
            bool lit=h.hit && (r.w>0 || any(introConst.sunColor.xyz>0));
            uint index;
            tiles.InterlockedAdd(lit?16u:20u,1u,index);
            if(lit)countEvent(22);
            else index=sizePx().x*sizePx().y-1u-index;
            tiles.Store(32u+index*4u,p.y*sizePx().x+p.x);
        }
        candidates.Store4(o,packR(r,h.instance));
        candidates.Store4(o+16,uint4(asuint(h.position),packGuide(h)));
        return;
    }
    if(!h.hit){
        if(stage==2){
            history.Store4(o,uint4(0));
            history.Store4(o+16,uint4(0));
            viewZ[p]=1e8;
            motionGuide[p]=0; normalGuide[p]=0;
            directDiff[p]=0;directSpec[p]=0;
        }else if(stage==3){
            specularGI[p]=0;specularInput[p]=0;
        }else if(stage==5){
            diffuseGI[p]=0;diffuseInput[p]=0;
        }
        if(stage==4)hdr[p]=float4(introConst.params0.w==0?introEnvironmentRadiance(-V):float3(0),1);
        return;
    }
    float3 df,sf;
    factors(h,V,df,sf);
    float z=max(.0001,dot(h.position-introConst.cameraPosition.xyz,introConst.cameraForward.xyz));
    if(stage==2 || stage==3 || stage==5){
        bool spec=stage==3;
        float3 signal=0,areaSum=0;
        if(stage==2){
            viewZ[p]=z;
#ifdef FRONTIER_METAL_PREVIEW
            normalGuide[p]=float4(h.shadingNormal,h.roughness);
#else
            normalGuide[p]=NRD_FrontEnd_PackNormalAndRoughness(h.shadingNormal,h.roughness,0);
#endif
            motionGuide[p]=float4(-motionBuffer[p],0,0);
            Reservoir r=spatialR(p,h,V,rng);
            LightSample a=evaluateLight(h,V,r.light,r.seed);
            float vis=r.w>0 && visibility(h,a)?1:0;
            if(r.light>uint(introConst.params2.x)+uint(introConst.params2.y))a.spec=0;
            float3 sunDiff=0,sunSpec=0;
            if(lights()>1u && any(introConst.sunColor.xyz>0)){
                LightSample sun=evaluateLight(h,V,0,rng.state);
                if(visibility(h,sun)){sunDiff=sun.diff;sunSpec=sun.spec;}
            }
            // A sun-only scene samples the sun through the reservoir itself.
            if(channel==kOutputSun && r.light!=0) vis=0;
            if(channel==kOutputLocal){
                if(r.light==0) vis=0;
                sunDiff=0;sunSpec=0;
            }
            directDiff[p]=float4(a.diff*(r.w*vis)+sunDiff,vis);
            directSpec[p]=float4(a.spec*(r.w*vis)+sunSpec,r.w>0?r.light+1:0);
            // Keep the unshadowed proposal. Visibility is re-tested every frame.
            // Dropping occluded samples here biases reuse toward bright paths.
            history.Store4(o,packR(r,h.instance));
            history.Store4(o+16,uint4(asuint(h.position),packGuide(h)));
            return;
        }
        float hd=0;
        float3 displacement=0;
        float2 moments;
        uint samples;
        if(queued){
            samples=1u+((job>>28)&7u);
            if((job>>31)!=0)introRngNext(rng);
            moments=readMoments(p,spec);
        }else samples=scheduleRays(p,h.roughness,spec,rng,moments);
        for(uint j=0;j<samples;++j){
            float dist;
            float3 areaDirect;
            float3 delta;
            PathSample path;
            float3 fresh=traceLobe(p,j==0 && (flags()&65536u)!=0,h,V,spec,rng,dist,areaDirect,delta,path);
            if(j==0 && reuseLobes()>(spec?1u:0u)){
                IntroRng shift;introRngInit(shift,p,uint(introConst.params0.y),spec?971:973);
                if(path.depth){
                    float3 suffix=max(0,fresh-path.prefix)/max(path.throughput,1e-8);
                    path.flux*=suffix;
                    fresh=path.prefix+path.throughput*reusePath(p,path.anchor,path.view,spec,path,suffix,shift);
                }else{
                    path.flux*=fresh;
                    fresh=reusePath(p,h,V,spec,path,fresh,shift);
                }
            }
            signal+=fresh;
            displacement+=delta;
            areaSum+=areaDirect;
            hd+=dist;
        }
        signal/=float(samples);
        if(flags()&8u)storeMoments(p,spec,moments,signal);
        if(spec && channel!=kOutputSun)directSpec[p]=float4(directSpec[p].rgb+areaSum/float(samples),directSpec[p].a);
        hd/=float(samples);
#ifdef FRONTIER_METAL_PREVIEW
        float3 raw=spec?directSpec[p].rgb:directDiff[p].rgb;
        float4 packed=float4(clamp((signal+raw)/(spec?sf:df),0,65504.0),min(hd,65504.0));
#else
        float normalized=REBLUR_FrontEnd_GetNormHitDist(hd,z,float3(3,.1,20),spec?h.roughness:1.0);
        float3 raw=spec?directSpec[p].rgb:directDiff[p].rgb;
        float4 packed=REBLUR_FrontEnd_PackRadianceAndNormHitDist((signal+raw)/(spec?sf:df),normalized,true);
#endif
        if(spec){
            if((flags()&128u)!=0 && h.roughness<.5 && normalMetal[p].w>=0 &&
               (introConst.params0.w==16 || introConst.params0.w==13 ||
                (introConst.params0.w==0 && h.metallic>.7))){
                float4 clip=previousTransform(0,h.position-V*hd+displacement/float(samples));
                if(clip.w>.001){
                    float2 uv=(float2(p)+.5)/introConst.extentAndInv.xy;
                    float2 mv=demoNdcToFramebufferUv(clip.xy/clip.w)-uv;
                    motionGuide[p]=float4(lerp(mv,motionGuide[p].xy,smoothstep(.1,.5,h.roughness)),0,0);
                }
            }
            specularGI[p]=float4(signal,hd);
            specularInput[p]=packed;
        }else{
            diffuseGI[p]=float4(signal,hd);
            diffuseInput[p]=packed;
        }
        return;
    }
    if(channel!=0){
        float3 indirect=channel==kOutputReflection ? specularGI[p].rgb :
                       channel==kOutputDiffuseGI ? diffuseGI[p].rgb : diffuseGI[p].rgb+specularGI[p].rgb;
        hdr[p]=float4(frontierOutput(channel,directDiff[p].rgb+directSpec[p].rgb,indirect,
            h.emissive,h.albedo,h.shadingNormal,h.roughness,h.metallic,z,motionBuffer[p]),1);
        return;
    }
#ifdef FRONTIER_METAL_PREVIEW
    float3 d=df*filteredDiffuse[p].rgb;
    float3 s=sf*filteredSpecular[p].rgb;
#else
    float3 d=df*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(filteredDiffuse[p]).rgb;
    float3 s=sf*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(filteredSpecular[p]).rgb;
#endif
    float3 value=d+s+h.emissive;
    switch(uint(introConst.params0.w)){
    case 1:value=directDiff[p].rgb;break;
    case 2:value=directSpec[p].rgb;break;
    case 3:value=diffuseGI[p].rgb;break;
    case 4:value=specularGI[p].rgb;break;
    case 5:value=directDiff[p].aaa;break;
    case 6:value=directSpec[p].aaa;break;
    case 7:{ Reservoir r=unpackR(history.Load4(o));value=float3(r.w,r.m,0);break;}
    case 8:value=diffuseGI[p].aaa;break;
    case 9:value=specularGI[p].aaa;break;
    case 10:value=h.roughness;break;
    case 11:value=motionGuide[p].xyz;break;
    case 12:value=d;break;
    case 13:value=s;break;
    case 14:value=directDiff[p].rgb+directSpec[p].rgb+diffuseGI[p].rgb+specularGI[p].rgb+h.emissive;break;
    case 15:value=h.shadingNormal*.5+.5;break;
    case 16:value=(flags()&128u)!=0?motionGuide[p].xyz:float3(reflectionMotion(p,h.position,h.roughness,specularGI[p].w,motionGuide[p].xy),0);break;
    }
    hdr[p]=float4(value,1);
}
