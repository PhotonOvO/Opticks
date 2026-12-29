// Numeric AOV. The four rows in a trial record the sample, probability,
// direction, and an independent quadrature query. The Python audit
// integrates those queries without using the sampler as a quadrature rule.
float3 checkSurfaceDistribution(uint2 pixel)
{
    uint row=pixel.y/4, variant=row%16, family=variant/4;
    uint2 trial=uint2(pixel.x,row);
    IntroRng rng;
    introRngInit(rng,trial,uint(introConst.params3.w),5701);
    IntroHit h=(IntroHit)0;
    h.geoNormal=h.shadingNormal=float3(0,0,1);
    h.albedo=1;
    h.specularF0=-1;
    h.roughness=float4(.045,.32,.7,1)[variant%4];
    h.metallic=family==1 ? 1 : 0;
    h.transmission=family==3 ? .65 : 0;
    float nv=family==2 ? .025 : family==3 ? .7 : 1.;
    float3 V=float3(sqrt(1-nv*nv),0,nv);
    float3 f0=introF0(h);
    float energy;
    float p=introSpecProbability(h,V,f0,energy);
    float2 u=introRngNext2(rng);
    SurfaceSample s=scatterSurface(h,V,f0,p,u,rng);
    uint lane=pixel.y%4;
    if(lane==0)return s.weight;
    if(lane==1)return float3(s.kind,log2(1+s.pdf),s.mass);
    if(lane==2)return s.direction;
    float3 L;
    float2 q=introRngNext2(rng);
    float z=(trial.x+q.x)/introConst.extentAndInv.x;
    float phi=2*kIntroPi*q.y;
    float2 azimuth=float2(cos(phi),sin(phi));
    float invDensity=2*kIntroPi;
    float a=introAlpha(h);
    if(h.roughness<.7) {
        // A uniform grid misses narrow peaks. Use an independent 50:50
        // mixture of a GGX slope integral and uniform directions, *not* the
        // visible-normal algorithm or Fresnel probabilities under test.
        if(z<.5){
            float u=2*z;
            float slope=a*sqrt(u/max(1-u,1e-8));
            float3 m=normalize(float3(azimuth*slope,1));
            L=reflect(-V,m);
            if(dot(V,m)<=0 || L.z<=0)return float3(0,0,p);
        }else{
            z=2*z-1;
            L=float3(sqrt(max(0.,1-z*z))*azimuth,z);
        }
        float3 m=normalize(V+L);
        float q2=dot(m.xy,m.xy)+a*a*m.z*m.z;
        float den=a*a*m.z/(4*kIntroPi*q2*q2*max(dot(V,m),1e-8));
        invDensity=2/(1/(2*kIntroPi)+den);
    } else L=float3(sqrt(max(0.,1-z*z))*azimuth,z);
    return float3(invDensity*surfacePdf(h,V,L,a,p),
                  invDensity*introSurfaceResponse(h,f0,V,L,a).x,p);
}

// Probe real interfaces, using the same GGX and stack operations as a path.
// Force transmission where possible to isolate Snell's law and TIR from
// random lobe choice. Beauty tests exercise the unconditioned probabilities.
float3 checkMediumPath(uint2 pixel,uint mode,float3 dir)
{
    MediumStack media=(MediumStack)0;
    float3 origin=introConst.cameraPosition.xyz;
    if(mode==14u)return analyticShadow(origin,dir,.0001,7.f,media);
    IntroRng rng;
    introRngInit(rng,pixel,0,uint(introConst.params3.w));
    uint highest=0,hits=0;
    [loop] for(uint i=0;i<12u;++i){
        IntroHit h=introTraceClosest(origin,dir,i);
        if(!h.hit || h.transmission<=0)break;
        setInterface(h,media);
        uint kind=h.thickness>0 ? surfaceGlass : surfaceThin;
        float3 l=introLobeDirection(h,-dir,kind,introRngNext2(rng));
        if(dot(l,l)<1e-6){
            if(mode==13u)return reflect(dir,h.shadingNormal);
            return float3(highest,media.count,-1);
        }
        if(mode==13u)return l;
        if(!crossInterface(media,h))return float3(-1);
        highest=max(highest,media.count);
        hits++;
        origin=introOffsetRay(h.position,l);
        dir=l;
    }
    if(mode==15u)return dir;
    return float3(highest,media.count,hits);
}
