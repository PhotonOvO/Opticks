float continuationPdf(float3 V, float3 L, float3 N, float alpha, float specProb)
{
    float nl = dot(N,L);
    if (nl <= 0.0f) return 0.0f;
    float nv = max(dot(N,V), 1e-4f);
    float nh = saturate(dot(N,normalize(V+L)));
    float a2 = alpha*alpha;
    float d = nh*nh*(a2-1.0f)+1.0f;
    float D = a2 / max(kIntroPi*d*d,1e-15f);
    return lerp(nl/kIntroPi, D*introSmithGGXG1(nv,alpha)/(4.0f*nv), specProb);
}

// Both proposal techniques evaluate the same two lobes. Return f * cos(theta)
// so cancellation at grazing angles happens before division by the mixture PDF.
void introLobes(IntroHit h, float3 F0, float3 V, float3 L, float alpha, out float3 diffuse, out float3 specular)
{
    float3 N = h.shadingNormal;
    float nl = saturate(dot(N,L));
    float nv = max(dot(N,V),1e-4f);
    diffuse=0; specular=0;
    if (nl <= 0.0f || dot(h.geoNormal,L)<=0.0f) return;
    float3 H = normalize(V+L);
    float3 F = introSchlickFresnel(F0,saturate(dot(V,H)));
    float nh = saturate(dot(N,H));
    float q = nh*nh*(alpha*alpha-1.0f)+1.0f;
    float D = alpha*alpha/max(kIntroPi*q*q,1e-15f);
    diffuse = (1.0f-F)*(1.0f-h.metallic)*(1-h.transmission)*h.albedo*(nl/kIntroPi);
    specular = D*introSmithGGXG2(alpha,nv,nl)*F/(4.0f*nv);
}


float3 introSurfaceResponse(IntroHit h, float3 F0, float3 V, float3 L, float alpha)
{
    float3 diffuse,specular;
    introLobes(h,F0,V,L,alpha,diffuse,specular);
    return diffuse+specular;
}

float introAlpha(IntroHit h) { return max(h.roughness*h.roughness,0.002f); }
float3 introF0(IntroHit h) { return h.specularF0.x>=0 ? h.specularF0 : lerp(float3(0.04f),h.albedo,h.metallic); }

float introSpecProbability(IntroHit h,float3 V,float3 F0,out float total)
{
    float3 F=introSchlickFresnel(F0,saturate(dot(h.shadingNormal,V)));
    float3 D=h.albedo*(1-h.metallic)*(1-F);
    float sw=max(F.x,max(F.y,F.z)),dw=max(D.x,max(D.y,D.z));
    total=sw+dw;
    return dw<=1e-5f ? 1.0f : clamp(sw/max(total,1e-8f),0.05f,0.95f);
}

float3 introLobeDirection(IntroHit h,float3 V,bool spec,float2 u)
{
    float3 N=h.shadingNormal;
    if(!spec) return introCosineHemisphere(u,N);
    float3 T,B;
    introBranchlessONB(N,T,B);
    float3 localV=float3(dot(V,T),dot(V,B),max(1e-4f,dot(N,V)));
    float3 m=introSampleVNDF(u,localV,N,introAlpha(h));
    return reflect(-V,normalize(T*m.x+B*m.y+N*m.z));
}

// The discrete transmission mass never enters the solid-angle density.
// A stratified primary samples one lobe with unit probability.
float surfacePdf(IntroHit h,float3 V,float3 L,float alpha,float pSpec)
{
    float mass=pSpec+(1-pSpec)*(1-h.transmission);
    if(mass<=0)return 0;
    return mass*continuationPdf(V,L,h.shadingNormal,alpha,pSpec/mass);
}

struct SurfaceSample {
    float3 weight;
    float pdf;
    bool transmitted;
};

SurfaceSample sampleSurface(IntroHit h,float3 V,float3 F0,float pSpec,bool spec,
                            bool stratified,bool transmit,float3 L,float guidePdf,float guideMix)
{
    SurfaceSample s=(SurfaceSample)0;
    s.transmitted=transmit;
    if(transmit){
        float3 F=introSchlickFresnel(F0,saturate(dot(h.shadingNormal,V)));
        s.weight=h.albedo*(1-h.metallic)*(1-F)/max(1-pSpec,1e-5);
        return s;
    }
    if(dot(L,h.geoNormal)<=0 || dot(L,h.shadingNormal)<=0)return s;
    float3 d,g;
    introLobes(h,F0,V,L,introAlpha(h),d,g);
    s.pdf=surfacePdf(h,V,L,introAlpha(h),pSpec);
    if(guideMix>0)s.pdf=lerp(s.pdf,guidePdf,guideMix);
    if(s.pdf>0)s.weight=(stratified?(spec?g:d):d+g)/s.pdf;
    return s;
}

float3 introSunDirection(float radius,inout IntroRng rng)
{
    float3 center=normalize(introConst.sunDirection.xyz);
    if(radius>0) return introSampleSunCone(center,radius,introRngNext2(rng));
    return center;
}

float3 introEmitterRadiance(IntroEmissiveLight e, uint tri, float2 bary)
{
    if(!introAcceptAlphaTest(e.meta.x,tri,bary)) return 0;
    float3 emitted=e.emissive.xyz;
    int tex=introMaterials[e.meta.x].textureIndices1.x;
    if(tex>=0 && uint(tex)<min(uint(introConst.sunColor.w),kRTBindlessMaterialTextureCapacity)){
        float2 uv=rtInterpolateUV(introInstances[e.meta.x],tri,bary,introVertexArena,introIndexArena);
        emitted*=introBindlessTextures[NonUniformResourceIndex(uint(tex))].SampleLevel(introLinear,uv,0).rgb;
    }
    return emitted;
}
