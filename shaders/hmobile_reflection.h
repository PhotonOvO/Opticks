// One ray per 2x2 footprint, followed by a depth/normal-aware resolve.
// The first 128 words of u0 hold the log luminance histogram.
StructuredBuffer<uint> previousSamples DEMO_REGISTER(t3);
ByteAddressBuffer posedVertices DEMO_REGISTER(t2);
Texture2D<float4> surfaceColor DEMO_REGISTER(t1);
Texture2D<float4> surfaceNormal DEMO_REGISTER(t5);
StructuredBuffer<float4> cameraColumns DEMO_REGISTER(t15);

float4 transformCamera(uint col, float4 p)
{
    return cameraColumns[col]*p.x + cameraColumns[col+1]*p.y +
           cameraColumns[col+2]*p.z + cameraColumns[col+3]*p.w;
}

float3 surfaceDirection(float2 oct)
{
    float2 xy=oct*2-1;
    float3 n=float3(xy,1.-abs(xy.x)-abs(xy.y));
    if(n.z<0.) n.xy=(1.-abs(n.yx))*float2(n.x>=0?1.:-1.,n.y>=0?1.:-1.);
    return normalize(n);
}

uint recordIndex(uint2 xy,uint width)
{
    return 128u+4u*(xy.x+xy.y*((width+1u)/2u));
}
uint packPair(float2 v)
{
    uint2 h=f32tof16(v);
    return h.x|(h.y<<16u);
}
float2 unpackPair(uint word)
{
    return f16tof32(uint2(word&65535u,word>>16u));
}
#ifndef HMOBILE_RESOLVE
float3 traceGloss(float3 origin,float3 dir,float rough,out float3 classification,out float travel)
{
    travel=75.;
    RayDesc ray;
    ray.Origin=origin;
    ray.Direction=dir;
    ray.TMin=.004;
    ray.TMax=75.;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(sceneAS,RAY_FLAG_NONE,0xff,ray);
    while(query.Proceed())
    {
        if(query.CandidateType()==CANDIDATE_NON_OPAQUE_TRIANGLE &&
           acceptCandidate(query.CandidateInstanceID(),query.CandidatePrimitiveIndex(),query.CandidateTriangleBarycentrics()))
            query.CommitNonOpaqueTriangleHit();
    }
    if(query.CommittedStatus()!=COMMITTED_TRIANGLE_HIT)
    {
        classification=float3(0,0,1);
        return max(0.,environmentTex.SampleLevel(linearSampler,flaxDirectionToEquirectUV(dir),
                     clamp(rough*8.,1.,5.)).rgb)*ddgi.environmentParams.y;
    }
    float t=query.CommittedRayT();
    travel=t;
    float3 p=origin+dir*t;
    float4 clip=transformCamera(8,float4(p,1));
    classification=clip.w<=0 || any(abs(clip.xy)>clip.w) ? float3(1,0,0) : float3(0,1,0);
    uint id=query.CommittedInstanceID();
    RTMaterialData mat=materials[id];
    float3 n;
    float2 uv;
    RTInstance inst=instances[id];
    if(id==cascadePush.actorInstance)
    {
        classification=float3(0,1,1);
        travel=-t; // Animated hits never carry history.
        inst.geometry.x=0;
        rtInterpolateNormalAndUV(inst,query.CommittedPrimitiveIndex(),
            query.CommittedTriangleBarycentrics(),dir,posedVertices,indices,n,uv);
    }
    else
        rtInterpolateNormalAndUV(inst,query.CommittedPrimitiveIndex(),
            query.CommittedTriangleBarycentrics(),dir,vertices,indices,n,uv);
    float mip=rtComputeRayConeMip(t,rough);
    float3 base=mat.baseColorFactor.rgb*materialSample(mat.textureIndices0.x,uv,mip).rgb;
    float3 emitted=mat.emissiveFactor.rgb*mat.emissiveFactor.w*materialSample(mat.textureIndices1.x,uv,mip).rgb;
    float3 sun=ddgi.sceneLightDirection.xyz;
    float3 light=evaluateFlaxRadianceSources(p,n,.009);
    if(dot(n,sun)>0 && visibleToLight(p,n,sun,65.,.009))
        light+=ddgi.sceneLightColor.rgb*saturate(dot(n,sun));
    float3 bounce=sampleFlaxDDGIIrradiance(ddgi,historyData,historyDistance,historyIrradiance,
                           p,n,-dir,ddgi.environmentParams.z,ddgi.environmentParams.w,1.,0u,0);
    if(all(isfinite(bounce))) light+=max(bounce,0.);
    light+=float3(.13,.16,.21)*(.55+.45*saturate(n.y));
    return emitted+saturate(base)*light/kFlaxDDGIPi;
}

[numthreads(8,8,1)]
void CS_TraceRays(uint3 dispatchId : SV_DispatchThreadID)
{
    uint width,height;
    probesTrace.GetDimensions(width,height);
    uint mode=cascadePush.multiBounce;
    bool debugHits=mode==2;
    uint2 anchor=dispatchId.xy*(debugHits ? 1u : 2u);
    if(any(anchor>=uint2(width,height))) return;
    // Pre-reflection luminance, 1/64 density. Each sampled pixel belongs
    // to this thread and is read before it is modified.
    if(all((anchor&7u)==0u))
    {
        float lum=dot(probesTrace[anchor].rgb,float3(.2126,.7152,.0722));
        uint bin=uint(clamp(8.*(log2(max(lum,.001))+10.),0.,127.));
        InterlockedAdd(activeProbes[bin],1u);
    }
    if(mode==0) return;
    uint idx=recordIndex(dispatchId.xy,width);
    if(!debugHits) activeProbes[idx]=0u;
    uint2 pixel=anchor;
    float4 packed=surfaceNormal.Load(int3(pixel,0));
    float4 base=surfaceColor.Load(int3(pixel,0));
    bool glass=packed.b<0.;
    float d=glass ? -packed.b : probesData.Load(int3(pixel,0)).r;
    float rough=glass ? .065 : max(base.a,.055);
    if(d<=.0001 || rough>=.40)
    {
        if(debugHits) probesTrace[pixel]=float4(0,0,0,1);
        return;
    }
    float2 uv=(float2(pixel)+.5)/float2(width,height);
    float4 world=transformCamera(12,float4(demoFramebufferUvToNdc(uv),d,1));
    float3 p=world.xyz/world.w;
    float3 v=normalize(cameraColumns[48].xyz-p);
    float3 n=surfaceDirection(packed.xy);
    // The water film is planar even where its substrate is embossed.
    // Retain the relief for direct light, roughness, and the wet/dry mask.
    if(!glass && packed.b<.05 && n.y>.97)
        n=normalize(lerp(n,float3(0,1,0),1.-smoothstep(.20,.36,rough)));
    if(dot(n,v)<0.) n=-n;
    // Anchor the ray to the unjittered pixel on the receiver's tangent plane.
    // Raster jitter still supplies subpixel coverage for MetalFX.
    if(!debugHits)
    {
        float2 center=(float2(anchor)+1.)/float2(width,height);
        float4 ref=transformCamera(32,float4(demoFramebufferUvToNdc(center),d,1));
        float3 eye=cameraColumns[48].xyz;
        float3 direction=ref.xyz/ref.w-eye;
        float divisor=dot(direction,n);
        if(abs(divisor)>.001)
        {
            float scale=dot(p-eye,n)/divisor;
            if(abs(scale-1.)<.035)
            {
                p=eye+direction*scale;
                v=-normalize(direction);
            }
        }
    }
    float3 r=reflect(-v,n);
    float3 classification;
    float travel;
    float3 incoming=traceGloss(p+n*(glass?.012:.019),r,rough,classification,travel);
    if(debugHits)
    {
        probesTrace[pixel]=float4(classification,1);
        return;
    }
    if(!all(isfinite(incoming))) return;
    // Soft shoulder for subpixel emitters, retaining their hue.
    incoming=max(incoming,0.);
    float peak=max(incoming.x,max(incoming.y,incoming.z));
    float limit=glass ? 8. : 2.4;
    incoming*=limit/(limit+max(peak-.75,0.));
    // Reproject the virtual image behind a locally planar reflector. Reject
    // disocclusions, moving actor hits, changes of receiver and large motion.
    if(cascadePush.cascadeIndex!=0 && travel>0.)
    {
        float4 prev=transformCamera(36,float4(p-v*travel,1.));
        float2 oldUv=prev.xy/max(prev.w,1e-5)*float2(.5,-.5)+.5;
        float2 q=oldUv*float2(width,height)*.5;
        float drift=length(q-(float2(dispatchId.xy)+.5));
        if(prev.w>0. && drift<6. && all(oldUv>=0.) && all(oldUv<1.))
        {
            uint j=recordIndex(uint2(q),width);
            float z=asfloat(previousSamples[j]);
            float2 dn=packed.xy-unpackPair(previousSamples[j+1]);
            float2 bt=unpackPair(previousSamples[j+3]);
            if((z<0.)==glass && abs(abs(z)-d)<.04*d && dot(dn,dn)<.0016 && bt.y>0.)
            {
                float3 old=float3(unpackPair(previousSamples[j+2]),bt.x);
                float hold=lerp(.90,.30,smoothstep(.05,1.2,drift));
                hold*=1.-smoothstep(2.,6.,drift);
                if(drift>.15 && abs(bt.y-travel)>.15*travel) hold=0.;
                incoming=lerp(incoming,old,hold);
            }
        }
    }
    activeProbes[idx]=asuint(glass ? -d : d);
    activeProbes[idx+1]=packPair(packed.xy);
    activeProbes[idx+2]=packPair(incoming.xy);
    activeProbes[idx+3]=packPair(float2(incoming.z,travel));
}
#else
// Compute AO and contact visibility before temporal reconstruction. Both use
// the same jittered depth and projection as rasterization, in render pixels.
float viewDepth(int2 q,int2 size)
{
    float d=probesData.Load(int3(clamp(q,int2(0),size-1),0)).r;
    return cameraColumns[7].z/max(d+cameraColumns[6].z,1e-7);
}

float visibility(int2 pixel,int2 size,float3 p,float3 n,float z)
{
    if(z>42.) return 1.;
    float radius=clamp(abs(cameraColumns[5].y)*.27*size.y/z,3.,60.);
    float3 ray=(p-cameraColumns[48].xyz)/z;
    float3 dx=2.*cameraColumns[12].xyz/size.x;
    float3 dy=-2.*cameraColumns[13].xyz/size.y;
    float sum=0.;
    [unroll] for(int i=0;i<6;i++)
    {
        float a=1.04719755*(i+.25);
        float2 dir=float2(cos(a),sin(a));
        float horizon=0;
        [unroll] for(int j=0;j<2;j++)
        {
            float2 offset=round(dir*(j==0 ? min(4.,radius*.35) : radius*.78));
            float tap=viewDepth(pixel+int2(offset),size);
            float3 delta=ray*(tap-z)+(dx*offset.x+dy*offset.y)*tap;
            float r2=dot(delta,delta);
            float h=dot(n,delta)*rsqrt(max(r2,1e-7));
            horizon=max(horizon,(h-.11)*saturate(1.-r2*1.75));
        }
        sum+=horizon;
    }
    float contact=0.;
    float3 sun=normalize(float3(-.23,1.,.12));
    if(dot(n,sun)>.05)
    {
        float4 start=transformCamera(8,float4(p+n*.014,1.));
        float4 delta=transformCamera(8,float4(sun*.052,0.));
        [unroll] for(int k=1;k<=7;k++)
        {
            float4 h=start+k*delta;
            float2 q=h.xy/h.w*float2(.5,-.5)+.5;
            float dz=h.w-viewDepth(int2(q*size),size);
            float occlusion=smoothstep(.006,.022,dz)*(1.-smoothstep(.056,.092,dz));
            if(all(q>0.) && all(q<1.))
                contact=max(contact,occlusion*(1.-smoothstep(4.,8.,float(k))));
        }
    }
    return lerp((1.-.89*sum/6.)*(1.-.32*contact),1.,smoothstep(18.,42.,z));
}

[numthreads(8,8,1)]
void CS_TraceRays(uint3 dispatchId : SV_DispatchThreadID)
{
    uint w,h;
    probesTrace.GetDimensions(w,h);
    int2 size=int2(w,h);
    int2 pixel=int2(dispatchId.xy);
    if(any(pixel>=size)) return;
    float4 mat=surfaceNormal.Load(int3(pixel,0));
    bool glass=mat.b<0.;
    float d=glass ? -mat.b : probesData.Load(int3(pixel,0)).r;
    if(d<=.0001) return;
    float2 uv=(float2(pixel)+.5)/float2(size);
    float4 world=transformCamera(12,float4(demoFramebufferUvToNdc(uv),d,1));
    float3 p=world.xyz/world.w;
    float3 n=surfaceDirection(mat.xy);
    float4 hdr=probesTrace[pixel];
    float4 color=surfaceColor.Load(int3(pixel,0));
    if(cascadePush.multiBounce!=0 && (glass || color.a<.40))
    {
        float3 total=0.;
        float weight=0.;
        int2 origin=pixel/2;
        int2 delta=(pixel&1)*2-1;
        [unroll] for(int i=0;i<4;i++)
        {
            int2 tap=clamp(origin+delta*int2(i&1,i>>1),int2(0), (size-1)/2);
            uint idx=recordIndex(uint2(tap),w);
            float depth=asfloat(activeProbes[idx]);
            if((depth<0.)!=glass || abs(abs(depth)-d)>.05*d) continue;
            float2 diff=unpackPair(activeProbes[idx+1])-mat.xy;
            float k=saturate(1.-dot(diff,diff)*260.);
            // Half-grid tent with a minimum footprint on smooth reflections.
            float2 f=float2(.30);
            k*=((i&1)!=0 ? f.x : 1.-f.x)*((i&2)!=0 ? f.y : 1.-f.y);
            total+=k*float3(unpackPair(activeProbes[idx+2]),unpackPair(activeProbes[idx+3]).x);
            weight+=k;
        }
        float3 v=normalize(cameraColumns[48].xyz-p);
        float grazing=pow(1.-saturate(abs(dot(n,v))),5.);
        float3 f0=glass ? float3(.115) : lerp(float3(.04),color.rgb,saturate(mat.b));
        float3 f=f0+(max(glass ? 1.:1.-color.a,f0)-f0)*grazing;
        if(!glass && mat.b<.05 && n.y>.97)
            f*=1.+.65*(1.-smoothstep(.10,.30,color.a));
        float strength=glass ? .84 : .88*(1.-smoothstep(.18,.40,color.a));
        hdr.rgb+=total*(strength/max(weight,.16))*f;
    }
    if(!glass) hdr.rgb*=visibility(pixel,size,p,n,1./world.w);
    probesTrace[pixel]=hdr;
}
#endif
