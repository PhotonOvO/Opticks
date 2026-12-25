// Frontier's raster primary and DXR secondary integrator. All radiance is scene-linear.
#define FRONTIER_HYBRID 1
#include "intro/intro_reference_pt.slang"
#include "NRD.hlsli"

[[vk::binding(10,0)]] Texture2D<float> zBuffer;
[[vk::binding(11,0)]] Texture2D<float4> baseRough;
[[vk::binding(12,0)]] Texture2D<float4> normalMetal;
[[vk::binding(13,0)]] Texture2D<float4> emissionBuffer;
[[vk::binding(14,0)]] Texture2D<float2> motionBuffer;
[[vk::binding(0,1)]] RWTexture2D<float4> hdr;
[[vk::binding(1,1)]] RWTexture2D<float4> diffuseInput;
[[vk::binding(2,1)]] RWTexture2D<float4> specularInput;
[[vk::binding(3,1)]] RWTexture2D<float4> normalGuide;
[[vk::binding(4,1)]] RWTexture2D<float> viewZ;
[[vk::binding(5,1)]] RWTexture2D<float4> motionGuide;
[[vk::binding(6,1)]] RWTexture2D<float4> filteredDiffuse;
[[vk::binding(7,1)]] RWTexture2D<float4> filteredSpecular;
[[vk::binding(8,1)]] RWTexture2D<float4> directDiff;
[[vk::binding(9,1)]] RWTexture2D<float4> directSpec;
[[vk::binding(10,1)]] RWTexture2D<float4> diffuseGI;
[[vk::binding(11,1)]] RWTexture2D<float4> specularGI;
[[vk::binding(12,1)]] RWByteAddressBuffer history;
[[vk::binding(13,1)]] RWByteAddressBuffer candidates;
[[vk::binding(14,1)]] RWByteAddressBuffer tiles;
[[vk::binding(15,1)]] RWByteAddressBuffer arguments;
[[vk::binding(16,1)]] RWByteAddressBuffer metrics;

uint2 sizePx(){return uint2(introConst.extentAndInv.xy);}
uint offsetOf(uint2 p){return 32u*(p.y*sizePx().x+p.x);}
uint flags(){return uint(introConst.params0.z);}
void countEvent(uint index){uint old;metrics.InterlockedAdd(index*4u,1u,old);}
float luminanceRt(float3 c){return dot(c,float3(.2126,.7152,.0722));}
float3 originOf(IntroHit h){return introOffsetRay(h.position,h.geoNormal)+h.geoNormal*introConst.params1.y;}
float3 unprojectRt(uint2 p,float depth){
    float2 uv=(float2(p)+.5)*introConst.extentAndInv.zw;
    float4 v=mul(introConst.inverseViewProjection,float4(demoFramebufferUvToNdc(uv),depth,1));
    return v.xyz/v.w;
}
IntroHit primaryHit(uint2 p){
    IntroHit h=(IntroHit)0;
    float z=zBuffer[p];
    h.hit=z>0.0001;
    h.position=unprojectRt(p,max(z,.0001));
    h.t=length(h.position-introConst.cameraPosition.xyz);
    if(!h.hit) return h;
    float4 a=baseRough[p], b=normalMetal[p];
    float2 f=b.xy*2-1;
    float3 n=float3(f,1-abs(f.x)-abs(f.y));
    if(n.z<0) n.xy=(1-abs(n.yx))*float2(n.x>=0?1:-1,n.y>=0?1:-1);
    h.geoNormal=h.shadingNormal=normalize(n);
    h.albedo=saturate(a.rgb);
    h.roughness=clamp(a.a,.045,1.0);
    h.metallic=saturate(b.z);
    float4 emission=emissionBuffer[p];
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
    NRD_MaterialFactors(h.shadingNormal,V,h.albedo*(1-h.metallic),introF0(h),h.roughness,d,s);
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
    a.diff*=1-h.transmission;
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
    Reservoir r;r.light=a.x;r.seed=a.y;r.w=asfloat(a.z);r.m=asfloat(a.w);return r;
}
uint4 packR(Reservoir r){return uint4(r.light,r.seed,asuint(r.w),asuint(r.m));}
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
Reservoir generateR(uint2 p,IntroHit h,float3 V,inout IntroRng rng){
    Reservoir dst=(Reservoir)0;
    float sum=0,selected=0;
    uint start=lights()>1u?1u:0u;
    uint n=lights()-start;
    uint samples=(flags()&1u)?min(n*2u,8u):1u;
    for(uint i=0;i<samples;++i){
        Reservoir r;
        r.light=start+min(uint(introRngNext(rng)*n),n-1);r.seed=rng.state; introRngNext(rng);
        r.w=float(n);r.m=1;
        mergeR(dst,sum,selected,r,h,V,rng);
        countEvent(0);
    }
    if((flags()&1u) && introConst.params3.x>0){
        int2 q=int2(floor(float2(p)+.5-motionBuffer[p]*sizePx()));
        bool valid=false;
        if(all(q>=0) && all(q<int2(sizePx()))){
            uint o=offsetOf(uint2(q));
            Reservoir old=unpackR(history.Load4(o));
            if(old.m>0 && compatible(h,history.Load4(o+16))){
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
        if(compatible(h,candidates.Load4(o+16))){
            Reservoir neighbor=unpackR(candidates.Load4(o));
            mergeR(dst,sum,sel,neighbor,h,V,rng);
        }
    }
    normalizeR(dst,sum,sel);
    return dst;
}

float3 traceLobe(IntroHit primary,float3 V,bool spec,inout IntroRng rng,out float firstDistance,out float3 areaDirect){
    areaDirect=0;
    float3 result=0,weight=1;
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
        float3 L=transmit?-V:introLobeDirection(h,V,chooseSpec,introRngNext2(rng));
        if(transmit){
            weight*=h.albedo*(1-h.metallic)*(1-introSchlickFresnel(F0,saturate(dot(N,V)))) /
                    max(1-probability,1e-5);
            previousPdf=0;
        }else{
        if(dot(L,N)<=0 || dot(L,h.geoNormal)<=0)break;
        float3 diff,gloss;
        introLobes(h,F0,V,L,alpha,diff,gloss);
        previousPdf=continuationPdf(V,L,N,alpha,probability);
        if(previousPdf<=0)break;
        if(depth>0 && h.transmission>0){
            diff*=1-h.transmission;
            previousPdf=continuationPdf(V,L,N,alpha,probability/(1-(1-probability)*h.transmission))*
                        (1-(1-probability)*h.transmission);
        }
        weight*=(depth==0 ? (spec?gloss:diff) : diff+gloss)/previousPdf;
        }
        if(!any(weight>0))break;
        countEvent(spec?7u:5u);
        float3 origin=transmit?introOffsetRay(h.position,L):originOf(h);
        IntroHit hit=introTraceClosest(origin,L,depth+1);
        if(!hit.hit){result+=weight*introEnvironmentRadiance(L);break;}
        countEvent(spec?8u:6u);
        if(transmit) result+=weight*hit.emissive;
        if(depth==0){
            firstDistance=hit.t;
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
                float pdf=continuationPdf(V,a.L,h.shadingNormal,introAlpha(h),nextProbability);
                mis=powerWeight(a.conditionalPdf/float(n),pdf);
            }
            result+=weight*(a.diff+a.spec)*(float(n)*mis);
        }
    }
    return result;
}

groupshared uint activeTile;
[shader("compute")]
[numthreads(8,8,1)]
void frontierHybridMain(uint3 tid:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID){
    uint stage=uint(introConst.params0.x);
    uint2 p=tid.xy;
    if(stage==0){
        if(all(p==0)){
            arguments.Store3(0,uint3(0,1,1));
            for(uint j=0;j<16;++j)metrics.Store(4*j,0);
        }
        return;
    }
    if(stage==3 && (flags()&2u)){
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
    IntroHit h=primaryHit(p);
    float3 V=normalize(introConst.cameraPosition.xyz-h.position);
    IntroRng rng; introRngInit(rng,p,uint(introConst.params0.y),stage*117u);
    uint o=offsetOf(p);
    if(stage==1){
        Reservoir r=(Reservoir)0;
        if(h.hit) r=generateR(p,h,V,rng);
        candidates.Store4(o,packR(r));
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
            normalGuide[p]=NRD_FrontEnd_PackNormalAndRoughness(h.shadingNormal,h.roughness,0);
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
            directDiff[p]=float4(a.diff*(r.w*vis)+sunDiff,vis);
            directSpec[p]=float4(a.spec*(r.w*vis)+sunSpec,r.w>0?r.light+1:0);
            // Keep the unshadowed proposal. Visibility is re-tested every frame.
            // Dropping occluded samples here biases reuse toward bright paths.
            history.Store4(o,packR(r));
            history.Store4(o+16,uint4(asuint(h.position),packGuide(h)));
            return;
        }
        float hd=0;
        uint samples=uint(introConst.params2.z);
        for(uint j=0;j<samples;++j){
            float dist;
            float3 areaDirect;
            signal+=traceLobe(h,V,spec,rng,dist,areaDirect);
            areaSum+=areaDirect;
            hd+=dist;
        }
        signal/=float(samples);
        if(spec)directSpec[p]=float4(directSpec[p].rgb+areaSum/float(samples),directSpec[p].a);
        hd/=float(samples);
        float normalized=REBLUR_FrontEnd_GetNormHitDist(hd,z,float3(3,.1,20),spec?h.roughness:1.0);
        float3 raw=spec?directSpec[p].rgb:directDiff[p].rgb;
        float4 packed=REBLUR_FrontEnd_PackRadianceAndNormHitDist((signal+raw)/(spec?sf:df),normalized,true);
        if(spec){
            specularGI[p]=float4(signal,hd);
            specularInput[p]=packed;
        }else{
            diffuseGI[p]=float4(signal,hd);
            diffuseInput[p]=packed;
        }
        return;
    }
    float3 d=df*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(filteredDiffuse[p]).rgb;
    float3 s=sf*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(filteredSpecular[p]).rgb;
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
    }
    hdr[p]=float4(value,1);
}
