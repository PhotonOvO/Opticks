// Invertible synthetic density for PDF and frequency checks. The two
// rows of each group use identical coordinates and distinct observables.
float3 guideTrial(uint2 pixel){
    uint row=pixel.y%6;
    IntroRng rng;
    introRngInit(rng,uint2(pixel.x,pixel.y/6),randomFrame(),10733u);
    IntroHit h=(IntroHit)0;
    h.shadingNormal=h.geoNormal=normalize(float3(.2,-.95,.4));
    h.albedo=.7;
    h.roughness=.7;
    h.eta=1/1.5;
    h.specularF0=.04;
    float3 N=h.shadingNormal;
    GuideDistribution g=(GuideDistribution)0;
    g.mass[0]=float4(1,0,0,0);
    g.mass[1]=float4(0,0,0,2);
    g.mass[2]=float4(0,0,5,0);
    g.mass[4]=float4(0,0,0,8);
    g.mass[6]=float4(12,0,0,0);
    g.mass[7]=float4(0,0,0,4);
    g.total=32;g.fraction=.4;
    if(row==4){
        h.thickness=1;h.roughness=.045;
        float3 L=reflect(-N,N);
        SurfaceChoice c=chooseSurface(h,1,true,true,rng);
        SurfaceSample delta=sampleSurface(h,N,introF0(h),c,L,guideDensity(g,N,L),g.fraction);
        uint4 key;uint features;
        return float3(delta.pdf,delta.mass,guideKey(h,key,features)?1:0);
    }
    float pSpec=row<2?0:.25;
    bool separate=row<2;
    SurfaceChoice c=chooseSurface(h,pSpec,separate,false,rng);
    float2 u=introRngNext2(rng);
    float3 L=introLobeDirection(h,N,c.kind,u);
    bool selected=false;
    if(row==5){
        float3 base=L;
        g=(GuideDistribution)0;
        chooseGuide(g,N,c.kind,u,rng,L,selected);
        return float3(length(L-base),guideDensity(g,N,L),selected?1:0);
    }
    chooseGuide(g,N,c.kind,u,rng,L,selected);
    float density=guideDensity(g,N,L);
    SurfaceSample e=sampleSurface(h,N,introF0(h),c,L,density,g.fraction);
    float z=dot(N,L);
    if(row&1u)return float3(density,e.pdf,e.weight.x);
    return float3(z>0?guideBin(N,L):32u,selected?1:c.kind==surfaceGlossy?2:0,z);
}
