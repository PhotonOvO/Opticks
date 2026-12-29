// Frontier's raster primary and DXR secondary integrator. All radiance is scene-linear.
#define FRONTIER_HYBRID 1
#if defined(FRONTIER_RESIDENT_NO_EMITTERS) && !defined(FRONTIER_SIMPLE_OPAQUE)
#error Resident lighting requires the opaque transport specialization.
#endif
#include "frontier_wave_layout.h"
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
// The hybrid kernel has no reference-sun intensity multiplier. Store the
// exact 24-bit stream ID in that lane, independently of temporal generation.
uint randomFrame(){
    return (uint(introConst.params3.x)&0xffffffu) ^ (uint(introConst.sunDirection.w)*0x9e3779b9u);
}
uint flags(){return uint(introConst.params0.z);}
bool pathPass(){
#if defined(FRONTIER_PROGRAM_TEMPORAL) || defined(FRONTIER_PROGRAM_SPATIAL) || defined(FRONTIER_PROGRAM_VALIDATE)
    return true;
#elif defined(FRONTIER_PROGRAM_SURFACE) || defined(FRONTIER_PROGRAM_WAVE) || defined(FRONTIER_PROGRAM_RAYS)
    return false;
#else
    uint phase=uint(abs(introConst.params0.x));
    return phase>=27 && phase<=29;
#endif
}
uint reuseOptions(){return uint(introConst.sunColor.w)>>17;}
void countEvent(uint index){
    // Re-evaluation rays are extra sampling work. Do not mix them with
    // the independently audited primary sample and cache stream.
    if(pathPass() && index<211 && !(index>=16 && index<=21) && index!=28 && index!=29){
        if(index==5 || index==7)index=225;
        else if(index==4)index=226;
        else return;
    }
    uint old;
#ifdef FRONTIER_METAL_FX
    // Preserve exact counters, but avoid serializing an entire SIMD group
    // on a single address. Divergent histogram keys keep their own votes.
    if(WaveActiveAllEqual(index)){
        uint n=WaveActiveCountBits(true);
        if(WaveIsFirstLane())metrics.InterlockedAdd(index*4u,n,old);
        return;
    }
#endif
    metrics.InterlockedAdd(index*4u,1u,old);
}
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
bool streamedSurface(){return (uint(introConst.sunColor.w)&32768u)!=0;}

// The G-buffer contains the perturbed shading normal. A ray sampled
// above that normal may still point below the actual face. Reconstruct
// the local plane from the closest depth neighbor on each axis without
// crossing a silhouette. Fall back to the shading frame at isolated hits.
float3 planeTangent(int2 p,int2 step,float z,float3 origin){
    int2 hi=int2(sizePx())-1;
    int2 a=clamp(p-step,0,hi),b=clamp(p+step,0,hi);
    float za=zBuffer[a],zb=zBuffer[b];
    float da=all(a==p) || za<=.0001 ? 1e9 : abs(z-za);
    float db=all(b==p) || zb<=.0001 ? 1e9 : abs(z-zb);
    if(min(da,db)>.1*z)return 0;
    return da<db ? origin-unprojectRt(uint2(a),za) : unprojectRt(uint2(b),zb)-origin;
}
float3 surfacePlane(uint2 p,float z,float3 origin,float3 shading){
    float3 u=planeTangent(int2(p),int2(1,0),z,origin);
    float3 v=planeTangent(int2(p),int2(0,1),z,origin);
    float3 n=unitOrZero(cross(u,v));
    if(abs(dot(n,shading))<.1)return shading;
    return dot(n,introConst.cameraPosition.xyz-origin)<0 ? -n : n;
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
    h.shadingNormal=normalize(n);
    h.geoNormal=streamedSurface()?surfacePlane(p,z,h.position,h.shadingNormal):h.shadingNormal;
    h.albedo=saturate(a.rgb);
    h.roughness=a.a==0?0:clamp(a.a,.045,1.0);
    h.metallic=saturate(b.z);
    h.emissive=emission.xyz;
    h.transmission=saturate(emission.w);
    h.specularF0=-1;
    h.ior=1.5;
    h.eta=1/1.5;
    h.frontFace=true;
    h.coatNormal=h.shadingNormal;
#ifdef FRONTIER_SIMPLE_OPAQUE
    h.transmission=0;
#else
    if(emission.w==-8.f){
        // The ordinary G-buffer carries no UV or boundary identity. Only
        // tagged, layered pixels pay for a primary triangle lookup.
        float3 eye=introConst.cameraPosition.xyz;
        IntroHit layered=introTraceClosest(eye,normalize(h.position-eye),0);
        if(layered.hit){
            h=layered;
        }
    }else
#endif
    if(emission.w<0){
        h.specGloss=f32tof16(-emission.w)<0x5c00u;
        h.specularF0=frontierSpecularF0(emission.w,h.albedo,h.metallic);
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
// At indirect vertices the receiving lobe sets a finite footprint for
// a narrow transmission event. This is the width of the sampling kernel,
// not a change to a material or the primary surface guides.
float sheetWidth(IntroHit h,float minPdf){
    if(h.transmission<=0 || h.thickness>0 || h.ior<=1.00001f)return 0;
    if(h.roughness==0 && minPdf>=1)return 0;
    return max(introAlpha(h),.5f*sqrt(saturate(1.f-minPdf)));
}
float sheetEta(IntroHit h){return h.frontFace?1.f/h.ior:h.ior;}
float3 sheetDirection(IntroHit h,float3 V,float alpha,float2 u){
    return refract(-V,visibleNormal(h.shadingNormal,V,alpha,u),sheetEta(h));
}

// Visible-normal proposal and transmission Jacobian. The same f*cos is
// used when an analytic light samples L and when the BSDF samples L.
SurfaceSample sheetSample(IntroHit h,float3 V,float3 L,float alpha,float specProb){
    SurfaceSample s=(SurfaceSample)0;
    s.direction=L;s.kind=surfaceThin;
    float nv=dot(h.shadingNormal,V),nl=-dot(h.shadingNormal,L);
    if(nv<=0 || nl<=0 || dot(h.geoNormal,L)>=0)return s;
    float eta=sheetEta(h);
    float3 m=unitOrZero(eta*V+L);
    if(dot(m,V)<0)m=-m;
    float vm=dot(m,V),lm=dot(m,L);
    if(vm<=0 || lm>=0 || dot(m,h.shadingNormal)<=0)return s;
    float jac=-lm/max(1.e-20f,(eta*vm+lm)*(eta*vm+lm));
    float density=ggxDensity(h.shadingNormal,m,alpha)*vm*
        introSmithGGXG1(nv,alpha)/nv;
    float p=(1.f-specProb)*h.transmission;
    s.pdf=p*density*jac;
    if(s.pdf>0){
        // Non-volume surfaces have the same radiance measure on either
        // side. The IOR still enters the Fresnel term and the Jacobian.
        float response=(1.f-dielectricFresnel(vm,eta))*
            introSmithGGXG2OverG1v(alpha,nv,nl)*coatTransmission(h,V,L);
        s.weight=h.albedo*((1-h.metallic)*response*h.transmission/p);
    }
    return s;
}

static const float sunShadowDistance=1.e4f;
struct LightSample {
    float3 L; float distance;
    float3 diff; float3 spec;
    float target; float conditionalPdf; bool directional;
};
uint lights(){return 1u+uint(introConst.params2.x)+uint(introConst.params2.y)+uint(introConst.params3.y);}
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
// Pair opposite halves of the mesh CDF. Each pair has probability 2/N.
// A nonzero uniform component keeps visibility and texture replay supported.
float triangleWeight(RTInstance inst,uint tri,float3 origin,bool areaOnly){
    float3 a,b,c;
    emitterTriangle(inst,tri,a,b,c);
    // Opaque secondary vertices use the same area proposal to avoid a
    // centroid singularity when the emitter is near the shading point.
    if(areaOnly)return length(cross(b-a,c-a));
    float3 d=(a+b+c)/3.f-origin;
    float r2=max(dot(d,d),1.e-10f);
    return abs(dot(cross(b-a,c-a),d))*rsqrt(r2)/r2;
}
float firstTriangleProbability(RTInstance inst,uint first,uint halfCount,float3 origin,bool areaOnly){
    float a=triangleWeight(inst,first,origin,areaOnly);
    float b=triangleWeight(inst,first+halfCount,origin,areaOnly);
    return a+b>0 ? lerp(.5f,a/(a+b),.875f) : .5f;
}
#endif
float secondaryEmitterPdf(IntroHit h,IntroHit hit,float3 L,uint n){
    uint count=uint(introConst.params3.y);
    float pdf=hitLightPdf(hit,L,count,1.f/float(n));
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
    if(pdf>0){
        for(uint i=0;i<count;++i){
            IntroEmissiveLight e=introEmissiveLights[i];
            if(e.meta.x!=hit.instance)continue;
            uint k=e.meta.y/2;
            if(hit.primitive>=2*k)break;
            bool first=hit.primitive<k;
            float p=firstTriangleProbability(introInstances[hit.instance],
                first?hit.primitive:hit.primitive-k,k,h.position,h.transmission<=0);
            return pdf*2.f*(first?p:1.f-p);
        }
    }
#endif
    return pdf;
}
LightSample evaluateLight(IntroHit h,float3 V,uint index,uint seed,float sheet=-1.f){
    LightSample a=(LightSample)0;
    float3 radiance=0;
    float priority=1;
    uint points=uint(introConst.params2.x), localCount=points+uint(introConst.params2.y);
    if(index==0){
        IntroRng sunRng; sunRng.state=seed;
        a.L=introSunDirection(abs(introConst.params3.z),sunRng);
        a.distance=sunShadowDistance; a.directional=true;
        radiance=introConst.sunColor.xyz;
    }else if(index<=localCount){
        LightData l;
        if(index<=points) l=introPointLights[index-1]; else l=introSpotLights[index-1-points];
        float3 toLight=l.positionOrDirection-h.position;
        float r=length(toLight);
        if(r<.0001 || r>=l.range) return a;
        a.L=toLight/r; a.distance=r;
        radiance=introLocalRadiance(l,a.L,r);
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
    }else{
        IntroEmissiveLight e=introEmissiveLights[index-1-localCount];
        if(!e.meta.y) return a;
        IntroRng r; r.state=seed;
        float v=introRngNext(r)*e.meta.y;
        uint tri=min(uint(v),e.meta.y-1u);
        float relativePdf=1;
        uint k=e.meta.y/2;
        if(sheet>=0 && tri<2*k){
            uint first=tri<k?tri:tri-k;
            float prob=firstTriangleProbability(introInstances[e.meta.x],first,k,h.position,h.transmission<=0);
            bool left=(v-tri+float(tri>=k))*.5f<prob;
            tri=left?first:first+k;
            relativePdf=2.f*(left?prob:1.f-prob);
        }
        float2 u=introRngNext2(r);
        float2 bary=sqrt(u.x)*float2(1-u.y,u.y);
        RTInstance inst=introInstances[e.meta.x];
        float3 x,y,z;emitterTriangle(inst,tri,x,y,z);
        float3 edge=y-x, edge2=z-x;
        float3 toLight=x+edge*bary.x+edge2*bary.y-h.position;
        a.distance=length(toLight);
        if(a.distance<.001) return a;
        a.L=toLight/a.distance;
        float3 areaVector=cross(edge,edge2);
        // On closed emitter meshes the far surface is often occluded.
        // Use facing only as a positive RIS target factor. The normalized
        // reservoir weight compensates for it even for two-sided lights.
        if(sheet<0 && dot(areaVector,a.L)>0)priority=.5f;
        // Match PT's angular support. Coplanar samples have zero projected
        // area. Do not fetch the entire texture of a receiver from itself.
        if(streamedSurface() && abs(dot(areaVector,a.L))<=1e-4*length(areaVector))return a;
        float area=.5*abs(dot(areaVector,a.L));
        if(area<=1e-12f) return a;
        a.conditionalPdf=relativePdf*a.distance*a.distance/(area*float(e.meta.y));
        radiance=introEmitterRadiance(e,tri,bary)/a.conditionalPdf;
#endif
    }
    float alpha=introAlpha(h);
    if(index==0)alpha=max(alpha,abs(introConst.params3.z));
    if(sheet>0 && dot(a.L,h.geoNormal)<0){
        SurfaceSample transmission=sheetSample(h,V,a.L,sheet,0);
        a.spec=transmission.weight*transmission.pdf;
    }else introLobes(h,introF0(h),V,a.L,alpha,a.diff,a.spec);

    a.diff*=radiance;
    a.spec*=radiance;
    a.target=priority*luminanceRt(a.diff+a.spec);
    return a;
}
float3 visibilityClass(IntroHit h,LightSample a,MediumStack media,out bool transmitted){
    transmitted=false;
    if(a.target<=0) return 0;
    countEvent(4);
    float end=max(.0002,a.distance-2*introConst.params1.y-.0005);
    float3 start=dot(h.geoNormal,a.L)<0?introOffsetRay(h.position,-h.geoNormal):originOf(h);
    if(a.conditionalPdf>0)return introTraceVisibility(start,a.L,.0001,end) ? 1 : 0;
    return traceAnalyticShadow(start,a.L,.0001,end,media,a.directional,transmitted);
}
float3 visibility(IntroHit h,LightSample a,MediumStack media){
    bool transmitted;
    return visibilityClass(h,a,media,transmitted);
}
float3 directVisibility(IntroHit h,LightSample a,MediumStack media){
    bool transmitted;
    float3 vis=visibilityClass(h,a,media,transmitted);
    // Classify the actual connection without issuing another shadow query.
    if(introConst.params0.w==(transmitted?36.f:35.f))return 0;
    return vis;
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
// Stage 11 (light hierarchy) and stage 4 (native reconstruction) run
// in separate dispatches of the same pipeline. Share the allocation so
// reconstruction does not raise the threadgroup footprint of ray work.
groupshared float4 stageScratch[512];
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
        stageScratch[256+i]=sum;
    }
    for(uint step=128;step>0;step>>=1){
        GroupMemoryBarrierWithGroupSync();
        for(uint i=lane;i<step;i+=64){
            uint index=step+i;
            stageScratch[index]=stageScratch[2*index]+stageScratch[2*index+1];
        }
    }
    GroupMemoryBarrierWithGroupSync();
    for(uint i=lane;i<512;i+=64)if(i>0){
        float4 node=stageScratch[i];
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
    // Randomized stratification in the proposal CDF. All strata have the
    // same mass, so the mixture PDF used by RIS stays unchanged. Scramble
    // by pixel and stream, then rotate within each stratum over time.
    uint scramble=introHashCombine(introHashCombine(p.x,p.y),uint(introConst.sunDirection.w));
    uint phase=reversebits(uint(introConst.params3.x))^scramble;

    for(uint i=0;i<samples;++i){
        Reservoir r;
        float u=introRngNext(rng);
        if(samples>1u){
            // Avoid aligning periodic groups of emitters in different strata.
            float offset=float((phase^introHashCombine(i,scramble))>>8)*(1.f/16777216.f);
            u=min((float(i)+offset)/float(samples),.99999994f);
        }
        r.light=selectLight(h.position,u,r.w);r.seed=rng.state; introRngNext(rng);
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
                // Limit correlated history between one fresh batch and
                // the reservoir capacity, retaining discrete light coverage.
                old.m=min(old.m,max(float(n),floor(sqrt(16.f*float(samples)))));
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
        // The four rotations partition the 80 non-center offsets of
        // the 9x9 stencil. Sample each once, with no duplicate donors.
        int2 offset=int2(floor(introRngNext2(rng)*float2(4,5)))+int2(1,0);
        if(i&1u)offset=int2(-offset.y,offset.x);
        if(i&2u)offset=-offset;
        int2 q=int2(p)+offset;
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
#include "intro/frontier_cache.slang"
#include "intro/frontier_reservoir.slang"
#include "intro/frontier_reservoir_test.slang"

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
    uint histogram=budgetCounters+(spec?8u:0u);
    if(!(flags()&8u)){countEvent(histogram+cap-1);return cap;}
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
    samples=clamp(samples,1u,cap);
    countEvent(histogram+samples-1);
    return samples;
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
            if(hasPreviousPosition(aux.w))v=aux.xyz;
        }
        local+=weights[j]*v;
    }
    return reflect(previousTransform(hit.instance+2u,local).xyz-hit.position,N);
}

// ReSTIR replays the full path from the first sample's seed. The first
// eligible vertex is only needed by replay statistics, never by the queues.
// Storing depth+1 distinguishes a primary anchor from a missing one.
struct PathSample { uint firstAnchor; };
uint reuseLobes(){return (flags()>>11)&3u;}
uint pathBase(){return pixelStorage()+((flags()&4u)?2*cacheSlots()*cellBytes:0u);}
uint pathOffset(uint2 p,bool spec,uint previous){
    uint gen=(uint(introConst.params0.y)^previous)&1u;
    return pathBase()+48*((gen+(spec?2u:0u))*sizePx().x*sizePx().y+p.y*sizePx().x+p.x);
}
uint reuseMode(){return (flags()>>11)&3u;}
uint guideBase(){return pathBase()+96u*sizePx().x*sizePx().y*reuseMode();}
#include "intro/frontier_guide.slang"
#include "intro/frontier_guide_test.slang"
uint reuseScratch(uint2 p){
    uint base=guideBase()+((flags()&32768u)?2*guideSlots*guideBytes:0u);
    return base+112u*(p.y*sizePx().x+p.x);
}
uint outHistoryBase(){
    return reuseScratch(uint2(0))+(reuseMode()!=0?112u*sizePx().x*sizePx().y:0u);
}
void recordCandidate(uint2 p,bool spec,uint seed,float3 fresh){
    if(reuseMode()>uint(spec)){
        history.Store4(reuseScratch(p),uint4(asuint(fresh),seed));
        countEvent(211);
    }
}
// Mix the diffuse sampling component only. All continuous reflection
// techniques (including a glossy draw) must evaluate this same density.
float3 proposeDirection(uint2 p,IntroHit h,float3 V,uint kind,uint depth,
                        inout IntroRng rng,out float mixWeight,out float guidePdf){
    mixWeight=0;guidePdf=0;
    float2 u=introRngNext2(rng);
    float3 L=introLobeDirection(h,V,kind,u);
    if(!(flags()&32768u) || (!depth && kind!=surfaceDiffuse) ||
       (kind!=surfaceDiffuse && kind!=surfaceGlossy))return L;
    GuideDistribution g=guideAt(h,true);
    if(g.fraction<=0)return L;
    guideEvent(4+depth);
    mixWeight=g.fraction;
    bool selected;
    chooseGuide(g,h.shadingNormal,kind,u,rng,L,selected);
    if(selected){
        countEvent(25);
        guideEvent(20+depth);
    }
    guidePdf=guideDensity(g,h.shadingNormal,L);
    return L;
}
float guidedLightPdf(IntroHit h,float3 V,float3 L,float pSpec,bool terminal){
    float base=surfacePdf(h,V,L,introAlpha(h),pSpec);
    if(terminal || !(flags()&32768u))return base;
    GuideDistribution g=guideAt(h,false);
    return diffuseMixturePdf(base,h,L,pSpec,guideDensity(g,h.shadingNormal,L),g.fraction);
}

// Scalar and wavefront execution share a single bounce and the order of
// every stochastic decision. Only the scheduler and persistence differ.
struct TraceState {
    uint pixel, sampleIndex, depth;
    IntroRng rng;
    float3 origin;
    uint kind;
    float3 direction;
    float previousPdf;
    float3 weight;
    float minPdf;
    MediumStack media;
    float3 result;
    float firstDistance;
    float3 displacement;
    uint writeKey;
    float3 areaDirect;
    uint writeLocation;
    float3 prefix;
    uint cacheOctant;
    float3 prefixWeight;
    float3 cacheReach;
    int3 cacheGrid;
    float3 V;
};

TraceState newPath(uint2 p,uint j,float3 V,IntroRng rng){
    TraceState s=(TraceState)0;
    s.pixel=p.x+sizePx().x*p.y;
    s.sampleIndex=j;
    s.V=V;
    s.rng=rng;
    s.weight=1;
    s.minPdf=1.f;
    s.prefixWeight=1;
    s.firstDistance=introConst.params1.x;
    return s;
}

// One changed pair of primary sample coordinates. Consume every random
// dimension as usual, replacing the direction only at the mapped vertex.
struct PathShift { float3 direction; uint vertex; };
// A low-density prefix already integrates a finite footprint. Filter
// only the secondary scattering kernel. Keep the real surface for reuse,
// material guides and cache identity, and apply the same kernel to NEE,
// the competing BSDF proposal and the terminal emitter connection.
IntroHit secondaryKernel(IntroHit h,float minPdf){
    if(minPdf<1.f && h.thickness<=0){
        float width=sqrt(.5f*sqrt(1.f-minPdf));
        h.roughness=max(h.roughness,width);
        if(h.coat>0)h.coatRoughness=max(h.coatRoughness,width);
    }
    return h;
}
bool scatterPath(uint2 p,bool spec,IntroHit h,inout TraceState s,PathShift shift){
    if(s.depth>0)h=secondaryKernel(h,s.minPdf);
    float3 F0=introF0(h);
    float energy;
    float probability=introSpecProbability(h,s.V,F0,energy);
    if(energy<=1e-6f)return false;
    // Only the first event is stratified by NRD lobe. All later events
    // use the same diffuse/GGX mixture and solid-angle PDF as reference PT.
    SurfaceChoice choice=chooseSurface(h,probability,s.depth==0,spec,s.rng);
    bool transmit=crossesSurface(choice.kind);
    float mixWeight=0,guidePdf=0;
    float sheet=choice.kind==surfaceThin?sheetWidth(h,s.minPdf):0;
    float3 L;
    if(sheet>0)L=sheetDirection(h,s.V,sheet,introRngNext2(s.rng));
    else L=choice.kind==surfaceThin?refract(-s.V,h.shadingNormal,sheetEta(h)):proposeDirection(p,h,s.V,choice.kind,s.depth,s.rng,mixWeight,guidePdf);
    if(mixWeight>0)countEvent(24);
    if(shift.vertex==s.depth+1u)L=shift.direction;
    SurfaceSample event=sheet>0?sheetSample(h,s.V,L,sheet,choice.pSpec):
        sampleSurface(h,s.V,F0,choice,L,guidePdf,mixWeight);
    s.previousPdf=event.pdf;
    float3 incomingWeight=s.weight;
    s.weight*=event.weight;
    if(transmit && !crossInterface(s.media,h))return false;
    if(!any(s.weight>0))return false;
    countEvent(spec?7u:5u);
    countEvent(cellCounters+15u+s.depth);
    float3 origin=transmit?introOffsetRay(h.position,L):originOf(h);
    if(s.writeKey && s.depth==1)s.cacheOctant=octant(L);
    s.kind=event.kind;
    if(event.pdf>0)s.minPdf=min(s.minPdf,event.pdf);
    s.direction=L;
    s.origin=origin;
    if((flags()&32768u) && !pathPass() && !spec && !s.sampleIndex && !s.media.count && !transmit){
        float3 prefix=s.writeKey?s.prefix+s.prefixWeight*s.result:s.result;
        beginGuide(s.pixel,s.depth,h,L,prefix,s.prefixWeight*incomingWeight);
    }
    return true;
}

// Match Blender's default sample_clamp_indirect in scene-linear units.
// Apply once per light connection, after MIS, before sample accumulation.
// The cache stores incident radiance, independent of camera throughput.
float3 indirectEvent(float3 rgb,bool storeIncident){
    if(storeIncident || introConst.params3.z>=0)return rgb;
    const float limit=3.f*10.f;
    return rgb*(limit/max(limit,dot(abs(rgb),float3(1))));
}
void missPath(inout TraceState s){
    if(s.writeKey)s.cacheReach+=abs(s.direction)*introConst.params1.x;
    s.result+=indirectEvent(s.weight*introEnvironmentRadiance(s.direction),s.writeKey!=0 || s.depth==0);
}

void shadePath(bool spec,IntroHit h, inout IntroHit hit,inout TraceState s,inout PathSample path){
    float3 L=s.direction;
    bool transmit=crossesSurface(s.kind);
    uint n=max(lights()-1,1u);
    if(s.writeKey)s.cacheReach+=abs(s.direction)*hit.t;
    s.weight*=mediumTransmittance(s.media,hit.t);
    setInterface(hit,s.media);
    countEvent(spec?8u:6u);
    if(transmit && any(hit.emissive>0)){
        // Only secondary continuous sheet events have a competing
        // emitter-area proposal. Primary and discrete hits retain unit weight.
        float mis=1;
        if(s.depth>0 && s.kind==surfaceThin && s.previousPdf>0){
            float light=secondaryEmitterPdf(h,hit,L,n);
            mis=powerWeight(s.previousPdf,light);
        }
        s.result+=indirectEvent(s.weight*hit.emissive*mis,s.writeKey!=0 || s.depth==0);
    }
    // A sharp primary cannot be shifted reliably. In PT mode trace its
    // prefix explicitly until an eligible pair of rough vertices exists.
    bool canConnect=s.depth==0 ? (!spec || h.roughness>=.45) :
        ((flags()&4096u)!=0 && h.roughness>=.45 && h.metallic<=.5);
    if(pathPass() && !path.firstAnchor && canConnect && reuseLobes()>0 && !transmit && h.transmission==0 &&
       hit.transmission==0 && hit.roughness>.45 && hit.metallic<=.5 && luminanceRt(hit.emissive)<=0){
        path.firstAnchor=s.depth+1;
    }
    if(s.depth==0){
        s.firstDistance=hit.t;
        if(spec && (flags()&128u)!=0 && h.roughness<.5)
            s.displacement=reflectedDisplacement(hit,h.shadingNormal);
        if(spec && any(hit.emissive>0)){
            // Primary glossy paths and light proposals partition the same
            // integral. Use a common uniform-light proxy for the partition
            // even with a tree: RIS already corrects the actual proposal.
            float mis=1;
            if(s.previousPdf>0){
                float lightPdf=hitLightPdf(hit,L,uint(introConst.params3.y),1.f/float(n));
                if(lightPdf>0)mis=powerWeight(s.previousPdf,lightPdf);
            }
            s.areaDirect=s.weight*hit.emissive*mis;
        }
    }else if(!transmit && any(hit.emissive>0)){
        float lightPdf=secondaryEmitterPdf(h,hit,L,n);
        s.result+=indirectEvent(s.weight*hit.emissive*(s.previousPdf>0 ? powerWeight(s.previousPdf,lightPdf) : 1),s.writeKey!=0);
    }
    s.V=-L;
}

// A negative factor denotes a finite emitter. A zero factor is an
// inactive shadow. Keep the MIS multiplier separate until after visibility.
struct ShadowRay { float3 L; float distance; float3 rgb; float factor; };
struct ShadowPair { ShadowRay sun, localLight; };
ShadowRay makeShadow(LightSample light,float factor){
    ShadowRay ray;
    ray.L=light.L;
    // Preserve the light type across the fixed-size wave queue. A local
    // light may have exactly the same range as the sun's trace limit.
    ray.distance=light.directional?-light.distance:light.distance;
    ray.rgb=light.diff+light.spec;
    ray.factor=light.target<=0 ? 0 : light.conditionalPdf>0 ? -factor : factor;
    return ray;
}
float punctualPower(uint id,float3 position){
    uint points=uint(introConst.params2.x);
    LightData light;
    if(id<points)light=introPointLights[id];
    else light=introSpotLights[id-points];
    float3 d=light.positionOrDirection-position;
    float r=length(d);
    return luminanceRt(introLocalRadiance(light,d/max(r,1.e-5f),r));
}
// Pair distant indices so ordered local lights are not always neighbors.
// Each pair retains probability 2/n. Mesh emitters keep exactly 1/n,
// hence the BSDF-side MIS density and emitter replay remain unchanged.
uint secondaryLight(float3 position,uint n,float u,out float inversePdf){
    inversePdf=float(n);
    if(lights()==1u)return 0;
    uint localCount=uint(introConst.params2.x)+uint(introConst.params2.y);
    float v=u*n;
    uint index=min(uint(v),n-1u);
    uint pairs=localCount/2;
    if(index>=2*pairs)return index+1;
    uint i=index<pairs?index:index-pairs;
    float a=punctualPower(i,position),b=punctualPower(i+pairs,position);
    float prob=a+b>0 ? lerp(.5f,a/(a+b),.875f) : .5f;
    float t=(v-index+float(index>=pairs))*.5f;
    bool left=t<prob;
    inversePdf=.5f*float(n)/(left?prob:1.f-prob);
    return 1u+i+(left?0u:pairs);
}
ShadowPair generateShadows(IntroHit h,inout TraceState s){
    h=secondaryKernel(h,s.minPdf);
    ShadowPair work=(ShadowPair)0;
    float sheet=sheetWidth(h,s.minPdf);
    uint start=lights()>1u?1u:0u;
    uint n=lights()-start;
    if(start && any(introConst.sunColor.xyz>0)){
        work.sun=makeShadow(evaluateLight(h,s.V,0,s.rng.state,sheet),1);
        introRngNext(s.rng);
    }
    float inversePdf;
    uint id=secondaryLight(h.position,n,introRngNext(s.rng),inversePdf);
    LightSample a=evaluateLight(h,s.V,id,s.rng.state,sheet);
    introRngNext(s.rng);
    float mis=1;
#ifndef FRONTIER_RESIDENT_NO_EMITTERS
    if(a.target>0 && a.conditionalPdf>0){
        float nextEnergy;
        float nextProbability=introSpecProbability(h,s.V,introF0(h),nextEnergy);
        float pdf=sheet>0 && dot(a.L,h.geoNormal)<0 ?
            sheetSample(h,s.V,a.L,sheet,nextProbability).pdf :
            guidedLightPdf(h,s.V,a.L,nextProbability,s.depth+1u==uint(introConst.params2.w));
        mis=powerWeight(a.conditionalPdf/float(n),pdf);
    }
#endif
    work.localLight=makeShadow(a,inversePdf*mis);
    return work;
}
void resolveShadow(IntroHit h,ShadowRay ray,inout TraceState s){
    if(ray.factor==0)return;
    if(s.writeKey)s.cacheReach+=abs(ray.L*ray.distance);
    LightSample a=(LightSample)0;
    a.target=1;a.L=ray.L;a.distance=abs(ray.distance);a.directional=ray.distance<0;
    a.conditionalPdf=ray.factor<0 ? 1 : 0;
    float3 vis=visibility(h,a,s.media);
    if(any(vis>0))s.result+=indirectEvent(s.weight*vis*ray.rgb*abs(ray.factor),s.writeKey!=0);
}

// Pair the last light sample with a BSDF visibility ray. This completes
// direct MIS even on sharp lobes and includes transmission and delta paths
// outside the support of area NEE. Never scatter at the terminal endpoint.
bool needsTerminalVisibility(IntroHit h,TraceState s){
    return s.depth+1u==uint(introConst.params2.w) &&
           (introConst.params3.y>0 || introConst.params1.w>0);
}
void terminalVisibility(IntroHit h,inout TraceState s){
    if(!needsTerminalVisibility(h,s))return;
    h=secondaryKernel(h,s.minPdf);
    float energy;
    float3 F0=introF0(h);
    float p=introSpecProbability(h,s.V,F0,energy);
    if(energy<=1e-6)return;
    // Separate the endpoint draw from the barycentrics used by the light.
    IntroRng visibilityRng;
    visibilityRng.state=introHashCombine(s.rng.state,0x31b26953u);
    SurfaceChoice choice=chooseSurface(h,p,false,false,visibilityRng);
    bool crossing=crossesSurface(choice.kind);
    float sheet=choice.kind==surfaceThin?sheetWidth(h,s.minPdf):0;
    float2 u=introRngNext2(visibilityRng);
    float3 L=sheet>0?sheetDirection(h,s.V,sheet,u):
        choice.kind==surfaceThin?refract(-s.V,h.shadingNormal,sheetEta(h)):
        introLobeDirection(h,s.V,choice.kind,u);
    SurfaceSample event=sheet>0?sheetSample(h,s.V,L,sheet,choice.pSpec):
        sampleSurface(h,s.V,F0,choice,L,0,0);
    if(!any(event.weight>0))return;
    float3 start=crossing ? introOffsetRay(h.position,L) : originOf(h);
    countEvent(4);
    if(!pathPass())countEvent(252);
#ifdef FRONTIER_RESIDENT_NO_EMITTERS
    // The host verified there is no page feedback or emitter at this
    // endpoint. Preserve visibility and the spatial cache footprint.
    FrontierIntersection hit=traceIntersection(start,L,s.depth+2);
    bool visible=hit.instance==0xffffffffu;
    if(s.writeKey)s.cacheReach+=abs(L)*(visible?introConst.params1.x:hit.t);
    if(!visible)return;
    float3 emitted=introEnvironmentRadiance(L);
#else
    IntroHit end=introTraceClosest(start,L,s.depth+2);
    if(s.writeKey)s.cacheReach+=abs(L)*(end.hit?end.t:introConst.params1.x);
    float3 emitted;
    if(end.hit){
        MediumStack media=s.media;
        // The final connection may enter a fifth medium, but no subsequent
        // vertex needs its ID. Evaluate the entered absorber directly.
        if(crossing && h.thickness>0 && h.frontFace)emitted=end.emissive*exp(-h.absorption*end.t);
        else{
            if(crossing)crossInterface(media,h);
            emitted=end.emissive*mediumTransmittance(media,end.t);
        }
        if(any(emitted>0) && (!crossing || sheet>0) && event.pdf>0){
            float light=secondaryEmitterPdf(h,end,L,max(1u,lights()-1));
            emitted*=powerWeight(event.pdf,light);
        }
    }else emitted=introEnvironmentRadiance(L);
#endif
    if(!pathPass() && any(emitted>0))countEvent(253);
    s.result+=indirectEvent(s.weight*event.weight*emitted,s.writeKey!=0);
}

bool continuePath(IntroHit h,inout TraceState s){
    bool transmit=crossesSurface(s.kind);
    // Exclude first-hit direct lighting, emission and the primary BSDF from
    // the cached suffix. Never share a glossy or transmissive vertex.
    if(s.depth==0 && (flags()&4u) && introConst.params2.w>1 && !transmit && !s.media.count &&
       h.roughness>=.65 && h.metallic<=.5 && h.transmission==0 && dot(h.shadingNormal,s.V)>.35){
        countEvent(11);
        uint4 identity;
        uint features;
        if(!cacheIdentity(h,s.V,s.pixel+sizePx().x*sizePx().y*s.sampleIndex,identity,features)){
            countEvent(cellCounters+2);
            return true;
        }
        uint slot=cellHash(identity,features);
        CacheRecord cell=previousCell(slot);
        bool same=sameCell(cell,identity,features);
        if(same && !refreshCell(slot,cell)){
            // A single floor can span multiple rooms. Interpolate only
            // between populated, compatible lighting distributions. Never
            // replace a missing local observation with a neighbor.
            if(cell.count>=2 && any(cell.mean>0)){
                uint4 other=interpolateCell(h,s.pixel+sizePx().x*sizePx().y*s.sampleIndex,
                                           identity,(features>>29)&3u);
                if(any(other!=identity)){
                    CacheRecord neighbor=previousCell(cellHash(other,features));
                    if(sameCell(neighbor,other,features) && neighbor.count>=2){
                        float3 a=cell.mean,b=neighbor.mean;
                        float norm=dot(a,a)+dot(b,b);
                        float agreement=2.f*dot(a,b)/max(norm,1.e-12f);
                        float factor=.5f*smoothstep(.8f,1.f,agreement);
                        cell.mean=lerp(a,b,factor);
                    }
                }
            }
            if(cell.count>=4)countEvent(27);
            countEvent(10);
            countEvent(cellCounters+8+((features>>29)&3u));
            s.cacheOctant=0xffffffffu;
            s.result+=indirectEvent(s.weight*cell.mean,s.writeKey!=0);
            return false;
        }
        if(!cell.features)countEvent(cellCounters);
        else if(!same){
            countEvent(cellCounters+1);
            // Retain young records. Collisions always trace a fresh path.
            if(cell.age<4)return true;
        }else countEvent(cellCounters+11);
        countEvent(12);
        s.writeKey=features;
        s.writeLocation=identity.w;
        s.cacheGrid=asint(identity.xyz);
        s.prefix=s.result;s.prefixWeight=s.weight;
        s.result=0;s.weight=1;
    }
    return s.depth+1u<uint(introConst.params2.w);
}
float3 finishTrace(TraceState s,bool spec){
    if((flags()&32768u) && !pathPass() && !spec && !s.sampleIndex)
        finishGuide(s.pixel,s.depth,s.writeKey?s.prefix+s.prefixWeight*s.result:s.result,s.cacheOctant==0xffffffffu);
    uint id=s.pixel*2u+uint(spec);
    if(!pathPass() && (flags()&4u) && !s.sampleIndex && !s.writeKey)candidates.Store(pixelStorage()+16*id,0);
    if(s.writeKey!=0){
        if(!pathPass() && (!s.sampleIndex || !candidates.Load(pixelStorage()+16*id))){
            nominateCell(id,uint4(asuint(s.cacheGrid),s.writeLocation),s.writeKey,s.result,
                         s.cacheOctant,s.cacheReach);
        }
        return s.prefix+indirectEvent(s.prefixWeight*s.result,false);
    }
    return s.result;
}

float3 traceLobe(uint2 p,uint j,IntroHit h,float3 V,bool spec,inout IntroRng rng,
                 out float firstDistance,out float3 areaDirect,out float3 displacement,out PathSample path,PathShift shift){
    TraceState s=newPath(p,j,V,rng);
    path=(PathSample)0;
    for(uint depth=0;depth<uint(introConst.params2.w);++depth){
        s.depth=depth;
        if(!scatterPath(p,spec,h,s,shift))break;
        IntroHit hit=introTraceClosest(s.origin,s.direction,depth+1u);
        if(!hit.hit){missPath(s);break;}
        shadePath(spec,h,hit,s,path);
        h=hit;
        ShadowPair work=generateShadows(h,s);
        resolveShadow(h,work.sun,s);
        resolveShadow(h,work.localLight,s);
        terminalVisibility(h,s);
        if(!continuePath(h,s))break;
    }
    firstDistance=s.firstDistance;
    displacement=s.displacement;
    areaDirect=s.areaDirect;
    rng=s.rng;
    return finishTrace(s,spec);
}

void outputLobe(uint2 p,IntroHit h,float3 V,bool spec,uint samples,float2 moments,float3 signal,
                float hd,float3 displacement,float3 areaSum){
    float3 df,sf;
    factors(h,V,df,sf);
    float z=max(.0001,dot(h.position-introConst.cameraPosition.xyz,introConst.cameraForward.xyz));
    if(!pathPass() && reuseMode()>uint(spec)){
        uint at=reuseScratch(p);
        history.Store4(at+16,uint4(asuint(signal),samples));
        history.Store4(at+32,asuint(float4(displacement,hd)));
        history.Store3(at+48,asuint(areaSum));
        return;
    }
    signal/=float(samples);
    if(flags()&8u)storeMoments(p,spec,moments,signal);
    // A specular first hit on an emitter is an unobstructed segment.
    // Count it once, outside the transmitted shadow diagnostic.
    if(spec && introConst.params0.w!=64+kOutputSun && introConst.params0.w!=35.f)
        directSpec[p]=float4(directSpec[p].rgb+areaSum/float(samples),directSpec[p].a);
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
}

#include "intro/frontier_wave.slang"
#include "intro/frontier_reuse.slang"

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
        introRngInit(rng,p,randomFrame(),(spec?3u:5u)*117u);
        uint seed=rng.state;
        if(zBuffer[p]>.0001){
            float2 unused;
            samples=scheduleRays(p,clamp(primaryRoughness(p),.045,1.),spec,rng,unused);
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
    uint base=outHistoryBase();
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
#ifdef FRONTIER_METAL_FX
// Stats are immutable after input preparation. Only the final resolve writes
// the separate three-component history at byte offsets 32 through 43.
float3 localEstimate(uint2 p,out float3 mean,out float noise){
    uint at=outHistoryBase()+48u*(p.y*sizePx().x+p.x);
    float4 moments=asfloat(history.Load4(at));
    mean=moments.xyz;
    float variance=moments.w;
    float n=asfloat(history.Load(at+28));
    float strongest=asfloat(history.Load(at+44));
    float3 filtered=filteredDiffuse[p].rgb;
    float3 residual=mean-filtered;
    float power=dot(residual,residual);
    noise=variance/max(n-1.,1.);
    // Negative peak encodes a history consisting entirely of deterministic
    // mirror misses. There is no stochastic suffix for the filter to estimate.
    if(strongest<0)return mean;
    // Only restore statistically significant residuals. A lone impulse
    // has power comparable to the estimated noise of the mean.
    float trust=saturate((power-2.*noise)/(power+noise+1.e-10));
    // A dark pixel with no contributing paths has no reliable estimate
    // of the residual, even if all samples agree. Treat MetalFX as the
    // prior when the standard error exceeds the local signal.
    float signal=dot(mean,mean);
    float confidence=signal/(signal+400.f*noise+1.e-10f);
    // A compact highlight rejected by the temporal filter can still
    // carry significant energy. Use the measured dispersion to reject
    // isolated impulses when comparing the two estimators.
    float loss=1.f-luminanceRt(filtered)/max(luminanceRt(mean),1.e-8f);
    // A single firefly cannot supply evidence for its own recovery.
    // Ask whether the other observations also exceed the filtered value.
    float heldOut=max(0.f,n*luminanceRt(mean)-strongest)/max(1.f,n-1.f);
    float support=1.f-luminanceRt(filtered)/max(heldOut,1.e-8f);
    float peak=smoothstep(.50f,.85f,loss)*max(trust,smoothstep(.25f,.75f,support));
    // Even after holding out the maximum, a second rare path may
    // dominate. Use the uncertainty of the measured mean to shrink
    // the correction. Window totals still use every observation.
    float reliability=signal/(signal+4.f*noise+1.e-10f);
    float blend=max(peak*reliability,trust*confidence)*smoothstep(1.,8.,n);
    return lerp(filtered,mean,blend);
}
// An 8x8 group touches 12x12 overlapping 5x5 windows. Their union is
// 16x16. Zero padding clips the windows without duplicating edge energy.
// Scratch entries [0,256) contain input and reconstructed luminance.
// Entries [256,400) hold scale and fallback weights for each window.
void prepareEnergyWindows(uint2 origin,uint lane){
    [loop]for(uint i=lane;i<256;i+=64){
        int2 q=int2(origin)+int2(i%16,i/16)-4;
        float2 energy=0;
        if(all(q>=0) && all(q<int2(sizePx()))){
            float3 mean;
            float noise;
            float3 neighbor=localEstimate(uint2(q),mean,noise);
            energy=float2(luminanceRt(mean),luminanceRt(neighbor));
        }
        stageScratch[i]=float4(energy,0,0);
    }
    GroupMemoryBarrierWithGroupSync();
    [loop]for(uint i=lane;i<144;i+=64){
        uint base=(i/12)*16+i%12;
        float2 energy=0;
        [unroll]for(uint y=0;y<5;++y){
            float2 row=0;
            [unroll]for(uint x=0;x<5;++x)row+=stageScratch[base+16*y+x].xy;
            energy+=row;
        }
        stageScratch[256+i]=energy.y>1.e-8f?float4(energy.x/energy.y,0,0,0):float4(0,1,0,0);
    }
    GroupMemoryBarrierWithGroupSync();
}

#endif

// Replaying each AOV in a separate process can select a different hit at
// shared edges. Also measure the five stored terms on the actual Noisy path.
float3 channel16(float3 v){return f16tof32(f32tof16(v));}
void measureClosure(uint2 p,float3 emission,float3 composite){
    float3 dd=channel16(directDiff[p].rgb), ds=channel16(directSpec[p].rgb);
    float3 id=channel16(diffuseGI[p].rgb), ispec=channel16(specularGI[p].rgb);
    float3 e=channel16(emission), rawColor=channel16(composite);
    float3 total=(id+dd)+(ispec+ds)+e;
    float3 error=abs(total-rawColor)/max(abs(rawColor),1.e-4f);
    countEvent(closureCounters);
    if(any(dd>0))countEvent(closureCounters+2);
    if(any(ds>0))countEvent(closureCounters+3);
    if(any(id>0))countEvent(closureCounters+4);
    if(any(ispec>0))countEvent(closureCounters+5);
    if(any(e>0))countEvent(closureCounters+6);
    if(!all(isfinite(error)) || any(min(min(dd,ds),min(id,ispec))<0) || any(e<0))
        countEvent(closureCounters+7);
    uint old;
    metrics.InterlockedMax(4*(closureCounters+8),asuint(max(error.x,max(error.y,error.z))),old);
}

[shader("compute")]
[numthreads(8,8,1)]
void frontierHybridMain(uint3 tid:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID){
    // Negative opcodes carry a tile row offset for bounded Metal dispatches.
    bool banded=introConst.params0.x<0;
    uint stage=uint(abs(introConst.params0.x));
    uint2 p=tid.xy;
    uint firstRow=banded ? stage>>3 : 0;
    if(banded){
        stage &= 7u;
        p.y+=firstRow*8;
    }
#if defined(FRONTIER_PROGRAM_TEMPORAL)
    runPathReuse(p,27,introConst.cameraPosition.w<0);return;
#elif defined(FRONTIER_PROGRAM_SPATIAL)
    runPathReuse(p,28,introConst.cameraPosition.w<0);return;
#elif defined(FRONTIER_PROGRAM_VALIDATE)
    runPathReuse(p,29,introConst.cameraPosition.w<0);return;
#elif defined(FRONTIER_PROGRAM_WAVE) || defined(FRONTIER_PROGRAM_RAYS)
    runWave(stage,group.x*64u+local.y*8u+local.x);return;
#else
    if(pathPass()){runPathReuse(p,stage,introConst.cameraPosition.w<0);return;}
    if(stage==30){prepareGuide(group.x*64u+local.y*8u+local.x);return;}
    if(stage==31){publishGuide(group.x*64u+local.y*8u+local.x);return;}
    if(stage==4 && introConst.params0.w>=31 && introConst.params0.w<=33){
        if(all(p<sizePx()))hdr[p]=float4(inspectGuide(p.x+sizePx().x*p.y,uint(introConst.params0.w)),1);
        return;
    }
#ifndef FRONTIER_PROGRAM_SURFACE
    if(stage>=waveGenerate){runWave(stage,group.x*64u+local.y*8u+local.x);return;}
#endif
    if(stage==13){resolveCell(group.x*64u+local.y*8u+local.x);return;}
    if(stage==4 && introConst.params0.w==34){
        if(all(p<sizePx()))hdr[p]=float4(guideTrial(p),1);
        return;
    }
    if(stage==4 && introConst.params0.w==30){
        if(all(p<sizePx()))hdr[p]=float4(reservoirTrial(p),1);
        return;
    }
    if(stage==4 && introConst.params0.w>=25 && introConst.params0.w<=29){
        if(all(p<sizePx()))hdr[p]=float4(inspectCell(p.x+sizePx().x*p.y,uint(introConst.params0.w)),1);
        return;
    }
    if(stage==10){resolveTemporal(p);return;}
    if(stage==11){makeTree(local.y*8+local.x);return;}
    if(stage==14){prepareCell(group.x*64u+local.y*8u+local.x);return;}
    if(stage==0){
        if(all(p==0)){
            bool adaptiveQueue=(flags()&32u)!=0;
            if(adaptiveQueue){tiles.Store4(0,uint4(0));tiles.Store4(16,uint4(0));}
            arguments.Store3(0,uint3(0,adaptiveQueue?(sizePx().x*sizePx().y+4194239u)/4194240u:1u,1));
            for(uint j=0;j<waveMetricsBytes/16;++j)metrics.Store4(16*j,uint4(0));
            if((flags()&65536u)!=0){
                uint cap=uint(-introConst.cameraPosition.w);
                metrics.Store2(120,uint2(cap,waveBytes(cap)));
            }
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
        uint pitch=(sizePx().x+7)/8;
        uint ordinal=group.x;
        if(banded){
            ordinal+=(firstRow+group.y)*pitch;
            if(ordinal>=arguments.Load(0))return;
        }
        uint idx=tiles.Load(ordinal*4);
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
#ifdef FRONTIER_METAL_FX
    // All lanes must participate, including partial edge groups.
    if(stage==4 && introConst.params0.w<0)
        prepareEnergyWindows(p-local.xy,8*local.y+local.x);
#endif
    if(!valid)return;
#ifdef FRONTIER_METAL_FX
    if(stage==4 && introConst.params0.w<0){
        uint at=outHistoryBase()+48u*(p.y*sizePx().x+p.x);
        float4 stats=asfloat(history.Load4(at+16));
        float3 emission=stats.xyz;
        float n=stats.w;
        bool rawMean=introConst.params0.w<=-3.f;
        float3 mean;
        float noise;
        float3 resolved=localEstimate(p,mean,noise);
        if(n>=8.f){
            // Each pixel supplies 1/25 of its energy to each incident
            // window. Preserve the reconstructed contrast within it.
            float2 weights=0;
            [unroll]for(uint y=0;y<5;++y)
                [unroll]for(uint x=0;x<5;++x)
                    weights+=stageScratch[256+(local.y+y)*12+local.x+x].xy;
            resolved=(resolved*weights.x+mean*weights.y)/25.f;
        }
        // Stabilize the reconstructed signal after the initial MetalFX
        // transient. Keep the coverage integral of emission separate.
        if(n>6.f){
            float3 past=asfloat(history.Load3(at+32));
            resolved=lerp(past,resolved,1.f/min(n-5.f,12.f));
        }
        history.Store3(at+32,asuint(resolved));
        hdr[p]=float4((rawMean?mean:resolved)+emission,1);
        return;
    }
#endif
#ifdef FRONTIER_METAL_PREVIEW
    if(stage==7){filterMetal(p);return;}
#endif
    IntroHit h=primaryHit(p);
    float3 V=normalize(introConst.cameraPosition.xyz-h.position);
    // rt_view uses 0..37. Raw AOVs never read the denoised signals.
    const uint channel=uint(max(0.0, introConst.params0.w-64.0));
#ifdef FRONTIER_METAL_FX
    // MetalFX consumes scene-linear color and separate material guides.
    // Alias the REBLUR signals only after all secondary rays have finished.
    if(stage==8){
        float3 d=directDiff[p].rgb+diffuseGI[p].rgb;
        float3 s=directSpec[p].rgb+specularGI[p].rgb;
        bool separateEmission=introConst.params0.w<0;
        // A delta mirror has exactly one reflected direction. A direct
        // emitter hit on it is a coverage signal like visible emission.
        // Keep noisy indirect specular and finite lobes in MetalFX.
        float3 reflectedEmission=0;
        bool mirror=h.hit && h.roughness==0 && h.coat==0 && h.metallic==1;
        if(separateEmission && mirror){
            reflectedEmission=directSpec[p].rgb;
            s=specularGI[p].rgb;
        }
        uint view=uint(max(0.f,introConst.params0.w));
        float3 color=view==12?d:view==13?s:d+s+(separateEmission?float3(0):h.emissive);
        if(!h.hit) color=view==0?introEnvironmentRadiance(-V):float3(0);
        if(separateEmission){
            // Estimate bias from the same pre-filter radiance already submitted
            // to MetalFX. Stable full-resolution pixels can estimate a mean and
            // its uncertainty without additional samples, rays or reprojection.
            uint at=outHistoryBase()+48u*(p.y*sizePx().x+p.x);
            float3 raw=clamp(color,0,65504.f);
            IntroHit primary=h;
            float3 emission=primary.hit?primary.emissive+reflectedEmission:float3(0);
            float3 mean=raw;
            float variance=0, n=1;
            float strongest=luminanceRt(raw);
            bool exact=mirror && specularGI[p].w>=introConst.params1.x;
            bool stationary=introConst.params3.x>0 && introConst.params0.w==-2.f &&
                ((flags()&64u)==0u || all(abs(motionBuffer[p]*float2(sizePx()))<.01f));
            if(stationary){
                float4 previous=asfloat(history.Load4(at));
                float4 stats=asfloat(history.Load4(at+16));
                // Welford mean and population variance. Bound the influence of
                // old paths after the initial sample window.
                n=min(stats.w+1,32.f);
                // Track the largest contribution to the running sum, decaying
                // it with the same weights as the mean once the window fills.
                float priorPeak=asfloat(history.Load(at+44));
                exact=exact && priorPeak<0;
                strongest=max(strongest,abs(priorPeak)*((n-1.f)/stats.w));
                float3 delta=raw-previous.xyz;
                mean=previous.xyz+delta/n;
                variance=(previous.w+dot(delta,delta)/n)*(1.-1./n);
                emission=lerp(stats.xyz,emission,1.f/n);
            }
            history.Store4(at,asuint(float4(mean,variance)));
            history.Store4(at+16,asuint(float4(emission,n)));
            history.Store(at+44,asuint(exact?-max(strongest,1.e-20f):strongest));
        }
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
    IntroRng rng; introRngInit(rng,p,randomFrame(),stage*117u);
    uint o=offsetOf(p);
    if(stage==1){
        if(!h.hit){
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
        if(stage==4 && introConst.params0.w==14)countEvent(closureCounters+1);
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
            MediumStack exterior=(MediumStack)0;
            float3 vis=r.w>0 ? directVisibility(h,a,exterior) : float3(0);
            if(a.conditionalPdf>0){
                float glossy=surfacePdf(h,V,a.L,introAlpha(h),1.f);
                float light=a.conditionalPdf/float(max(1u,lights()-1u));
                a.spec*=powerWeight(light,glossy);
            }
            float3 sunDiff=0,sunSpec=0;
            if(lights()>1u && any(introConst.sunColor.xyz>0)){
                LightSample sun=evaluateLight(h,V,0,rng.state);
                float3 sunVis=directVisibility(h,sun,exterior);
                sunDiff=sun.diff*sunVis;sunSpec=sun.spec*sunVis;
            }
            // A sun-only scene samples the sun through the reservoir itself.
            if(channel==kOutputSun && r.light!=0) vis=0;
            if(channel==kOutputLocal){
                if(r.light==0) vis=0;
                sunDiff=0;sunSpec=0;
            }
            directDiff[p]=float4(a.diff*(r.w*vis)+sunDiff,luminanceRt(vis));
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
            moments=(flags()&8u)!=0 ? readMoments(p,spec) : float2(-1);
        }else samples=scheduleRays(p,h.roughness,spec,rng,moments);
        for(uint j=0;j<samples;++j){
            float dist;
            float3 areaDirect;
            float3 delta;
            PathSample path;
            uint seed=rng.state;
            float3 fresh=traceLobe(p,j,h,V,spec,rng,dist,areaDirect,delta,path,(PathShift)0);
            if(!j && reuseLobes()>uint(spec))recordCandidate(p,spec,seed,fresh);
            signal+=fresh;
            displacement+=delta;
            areaSum+=areaDirect;
            hd+=dist;
        }
        outputLobe(p,h,V,spec,samples,moments,signal,hd,displacement,areaSum);
        return;
    }
    if(channel!=0){
        float3 indirect=channel==kOutputReflection ? specularGI[p].rgb :
                       channel==kOutputDiffuseGI ? diffuseGI[p].rgb : diffuseGI[p].rgb+specularGI[p].rgb;
        hdr[p]=float4(frontierOutput(channel,directDiff[p].rgb+directSpec[p].rgb,indirect,
            h.emissive,h.albedo,h.shadingNormal,h.roughness,h.metallic,z,motionBuffer[p],h.transmission,introF0(h)),1);
        return;
    }
    float3 d,s;
    bool raw=(flags()&131072u)!=0;
    if(raw){
        d=directDiff[p].rgb+diffuseGI[p].rgb;
        s=directSpec[p].rgb+specularGI[p].rgb;
    }else{
#ifdef FRONTIER_METAL_PREVIEW
        d=df*filteredDiffuse[p].rgb;
        s=sf*filteredSpecular[p].rgb;
#else
        d=df*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(filteredDiffuse[p]).rgb;
        s=sf*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(filteredSpecular[p]).rgb;
#endif
    }
    float3 value=d+s+h.emissive;
    if(raw)value=directDiff[p].rgb+directSpec[p].rgb+diffuseGI[p].rgb+specularGI[p].rgb+h.emissive;
    switch(uint(introConst.params0.w)){
    case 35:case 36:value=directDiff[p].rgb+directSpec[p].rgb;break;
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
    case 17:value=min(z,65504.);break;
    case 18:value=h.albedo;break;
    case 19:value=h.metallic;break;
    case 20:value=h.emissive;break;
    case 21:value=h.transmission;break;
    case 22:value=introF0(h);break;
    case 23:value=float3(h.coat,h.coatRoughness,h.thickness);break;
    case 24:value=float3(h.ior,h.absorption.r,h.coatNormal.x);break;
    case 16:value=(flags()&128u)!=0?motionGuide[p].xyz:float3(reflectionMotion(p,h.position,h.roughness,specularGI[p].w,motionGuide[p].xy),0);break;
    }
    if(introConst.params0.w==14)measureClosure(p,h.emissive,value);
    hdr[p]=float4(value,1);
#endif
}
