// A null draw (e.g. a VNDF direction below the horizon) is absorbed.
// Event probabilities include these draws. The continuous PDF integrates
// only over valid solid angles and never includes Dirac mass.
#include "frontier_medium.slang"

static const uint surfaceDiffuse=1, surfaceGlossy=2, surfaceThin=3;
static const uint surfaceCoat=4, surfaceGlass=5, surfaceMirror=6;
bool crossesSurface(uint kind) { return kind==surfaceGlass || kind==surfaceThin; }
bool reflectsSurface(uint kind) { return kind==surfaceGlossy || kind==surfaceMirror || kind==surfaceCoat; }
struct SurfaceChoice {
    uint kind;
    float pSpec;
    bool stratified;
};
SurfaceChoice chooseSurface(IntroHit h,float specProbability,bool stratified,bool glossy,inout IntroRng rng)
{
    SurfaceChoice c;
    c.stratified=stratified;
    c.pSpec=stratified ? (glossy ? 1.f : 0.f) : specProbability;
    if(!stratified)glossy=introRngNext(rng)<specProbability;
    c.kind=glossy ? surfaceGlossy : surfaceDiffuse;
    if(glossy) {
        if(h.coat>0 && introRngNext(rng)<coatProbability(h))c.kind=surfaceCoat;
        else if(deltaInterface(h))c.kind=surfaceMirror;
    }else if(h.transmission>0 && introRngNext(rng)<h.transmission) {
        c.kind=h.thickness>0 ? surfaceGlass : surfaceThin;
    }
    return c;
}

float ggxDensity(float3 N,float3 H,float alpha)
{
    // Avoid 1 + (a² - 1) near normal incidence for very narrow lobes.
    float nh=saturate(dot(N,H));
    float3 v=cross(N,H);
    float a2=alpha*alpha;
    float q=dot(v,v)+a2*nh*nh;
    return a2/max(kIntroPi*q*q,1.e-15f);
}

float continuationPdf(float3 V, float3 L, float3 N, float alpha, float specProb)
{
    float nl = dot(N,L);
    if (nl <= 0.0f) return 0.0f;
    float nv = max(dot(N,V), 1e-4f);
    float D = ggxDensity(N,unitOrZero(V+L),alpha);
    return lerp(nl/kIntroPi, D*introSmithGGXG1(nv,alpha)/(4.0f*nv), specProb);
}

// Directional transmission of the Schlick grazing term, integrated over
// GGX visible normals. The conservative rational envelope is tested against
// independent hemisphere integration in frontier_quality_furnace.py.
float baseTransmission(float mu,float a,float width,float tail)
{
    float x=1.f-saturate(mu);
    return saturate(1.f-x*x*x*x*x*(mu+a)/(mu+a+width)-tail*(1.f-mu*mu));
}

float3 diffuseBudget(IntroHit h,float3 f0,float nv,float nl,float alpha)
{
    float dielectric=1.f-h.metallic;
    if(h.specGloss || h.thickness>0 || h.transmission>0)
        return dielectric*(1.f-interfaceFresnel(h,f0,min(nl,nv)));
    // Remove the conductor component before applying interface losses.
    // dielectric * (1 - dielectricF0) also stays defined for pure metal.
    float3 available=clamp(dielectric+h.metallic*h.albedo-f0,0.f,dielectric);
    float width=16.f*alpha*alpha;
    float tail=.30f*alpha/(1.f+80.f*alpha*alpha);
    // Normalize the reciprocal product by an upper bound on its cosine
    // average. Integral of (1-mu)^5 is 1/21 under 2*mu dmu. The harmonic
    // mean of mu under that weighted kernel is 1/7 (Jensen bound).
    float avg=1.f-(alpha+1.f/7.f)/(21.f*(alpha+1.f/7.f+width))-.5f*tail;
    return available*(baseTransmission(nv,alpha,width,tail)*
                      baseTransmission(nl,alpha,width,tail)/avg);
}

#ifdef FRONTIER_HYBRID
// Kulla-Conty multiple scattering for opaque conductors. Fit the escaping
// energy deficit of unit-Fresnel height-correlated GGX, independent of
// geometry and lights. See frontier_quality_conductor.py for integration.
float2 ggxDeficit(float a,float nv,float nl)
{
    float2 q=float2(nv,nl)/(a+float2(nv,nl));
    float2 x=2*q-1;
    float y=2*a-1;
    float2 p0=2.417819744f+x*(3.526825774f+x*(3.770620104f+x*(2.960901752f+x*(4.477100975f+x*(6.896585286f+x*(4.173166733f))))));
    float2 p1=2.823915163f+x*(4.760671813f+x*(7.937956412f+x*(12.097967002f+x*(21.143244255f+x*(25.248864924f+x*(12.615555444f))))));
    float2 p2=0.888701489f+x*(1.772537450f+x*(4.695371526f+x*(15.746075274f+x*(37.859390127f+x*(43.684303298f+x*(18.736678081f))))));
    float2 p3=-0.485709027f+x*(-0.888785310f+x*(1.185984165f+x*(13.568718624f+x*(34.171558407f+x*(35.918836321f+x*(13.629369680f))))));
    float2 p4=-0.104646666f+x*(-0.360960838f+x*(0.689774219f+x*(5.680667908f+x*(11.815919171f+x*(10.685923462f+x*(3.702091703f))))));
    float2 deficit=saturate(q*(1-q)*(1-q)*(p0+y*(p1+y*(p2+y*(p3+y*p4)))));
    return deficit;
}
float3 conductorScatter(IntroHit h,float a,float nl,float2 deficit,float3 single)
{
    if(h.metallic<=0)return 0;
    float3 f=lerp(saturate(h.albedo),float3(1),1.f/21.f);
    // Cycles keeps the directional shape of the GGX lobe. For a
    // perfect conductor the corrected hemispherical integral is one.
    if(introConst.params3.z<0)
        return single*f*(h.metallic*deficit.x/max(1.e-5f,1.f-deficit.x));
    float y=2*a-1;
    // Cosine-weighted hemispherical mean of the same deficit.
    float avg=a*a*(1.19619009f+y*(-.95234891f+y*(.57123547f+
              y*(-.44064341f+y*(.3225664f-.10567418f*y)))));
    float3 bounces=f*f*(1-avg)/(1-f*avg);
    return bounces*(h.metallic*deficit.x*deficit.y*nl/(kIntroPi*avg));
}
#endif

// Both proposal techniques evaluate the same two lobes. Return f * cos(theta)
// so cancellation at grazing angles happens before division by the mixture PDF.
void introLobes(IntroHit h, float3 F0, float3 V, float3 L, float alpha, out float3 diffuse, out float3 specular)
{
    float3 N = h.shadingNormal;
    float nl = saturate(dot(N,L));
    float nv = max(dot(N,V),1e-4f);
    diffuse=0; specular=0;
    if (nl <= 0.0f || dot(h.geoNormal,L)<=0.0f) return;
    float3 H = unitOrZero(V+L);
    float3 F = interfaceFresnel(h,F0,saturate(dot(V,H)));
    float D = ggxDensity(N,H,alpha);
    diffuse = diffuseBudget(h,F0,nv,nl,alpha)*(1-h.transmission)*h.albedo*(nl/kIntroPi);
    if(!deltaInterface(h)){
        specular = D*introSmithGGXG2(alpha,nv,nl)*F/(4.0f*nv);
#ifdef FRONTIER_HYBRID
        if(!h.specGloss && h.transmission<=0 && (h.metallic>0 || introConst.params3.z<0)){
            float2 deficit=ggxDeficit(alpha,nv,nl);
            float3 single=D*introSmithGGXG2(alpha,nv,nl)*
                introSchlickFresnel(h.albedo,saturate(dot(V,H)))/(4.f*nv);
            specular+=conductorScatter(h,alpha,nl,deficit,single);
            if(introConst.params3.z<0 && h.thickness<=0){
                // Only the dielectric share of masked interface energy
                // can reach the substrate. Use symmetric support.
                float3 interfaceF0=clamp(F0-h.metallic*h.albedo,0.f,1.f-h.metallic);
                diffuse+=h.albedo*interfaceF0*(min(deficit.x,deficit.y)*nl/kIntroPi);
            }
        }
#endif
    }
    if(h.coat>0){
        float t=coatTransmission(h,V,L);
        diffuse*=t; specular*=t;
        float cnl=saturate(dot(h.coatNormal,L));
        float cnv=max(dot(h.coatNormal,V),.0001);
        if(cnl>0) {
            float a=coatAlpha(h);
            float Fc=introSchlickFresnel(float3(.04),saturate(dot(V,H))).x;
            specular+=h.coat*Fc*ggxDensity(h.coatNormal,H,a)*introSmithGGXG2(a,cnv,cnl)/(4*cnv);
        }
    }
}


float3 introSurfaceResponse(IntroHit h, float3 F0, float3 V, float3 L, float alpha)
{
    float3 diffuse,specular;
    introLobes(h,F0,V,L,alpha,diffuse,specular);
    return diffuse+specular;
}

float introAlpha(IntroHit h) { return max(h.roughness*h.roughness,0.002f); }
float3 introF0(IntroHit h)
{
    float eta=h.eta>0 ? h.eta : 1.f/1.5f;
    float f=(eta-1)/(eta+1);
    return h.specularF0.x>=0 ? h.specularF0 : lerp(float3(f*f),h.albedo,h.metallic);
}

float introSpecProbability(IntroHit h,float3 V,float3 F0,out float total)
{
    float3 F=interfaceFresnel(h,F0,saturate(dot(h.shadingNormal,V)));
    float3 D=h.albedo*(1-h.metallic)*(1-F);
    float sw=max(F.x,max(F.y,F.z)),dw=max(D.x,max(D.y,D.z));
    sw+=h.coat*.04;
    // A tilted microfacet can refract even above the macroscopic critical angle.
    if(h.thickness>0 && h.transmission>0 && !deltaInterface(h))dw=max(dw,.05);
    total=sw+dw;
    return dw<=1e-5f ? 1.0f : clamp(sw/max(total,1e-8f),0.05f,0.95f);
}

float3 visibleNormal(float3 N,float3 V,float a,float2 u)
{
    float3 T,B;
    introBranchlessONB(N,T,B);
    float3 localV=float3(dot(V,T),dot(V,B),max(1e-4f,dot(N,V)));
    float3 m=introSampleVNDF(u,localV,N,a);
    return normalize(T*m.x+B*m.y+N*m.z);
}

float3 introLobeDirection(IntroHit h,float3 V,uint kind,float2 u)
{
    float3 N=h.shadingNormal;
    if(kind==surfaceDiffuse)return introCosineHemisphere(u,N);
    if(kind==surfaceThin)return -V;
    if(kind==surfaceCoat)return reflect(-V,visibleNormal(h.coatNormal,V,coatAlpha(h),u));
    float3 m=deltaInterface(h) ? N : visibleNormal(N,V,introAlpha(h),u);
    if(kind==surfaceGlass)return refract(-V,m,h.eta);
    return reflect(-V,m);
}

float refractionPdf(IntroHit h,float3 V,float3 L,float alpha,float pSpec)
{
    if(h.thickness<=0 || deltaInterface(h) || abs(h.eta-1)<1e-6 || dot(L,h.geoNormal)>=0)return 0;
    float3 m=unitOrZero(h.eta*V+L);
    if(dot(m,V)<0)m=-m;
    float vm=dot(V,m), lm=dot(L,m);
    float nv=dot(h.shadingNormal,V);
    if(nv<=0 || dot(m,h.shadingNormal)<=0 || lm>=0 || vm<=0)return 0;
    float jac=abs(lm)/max(1.e-20f,(h.eta*vm+lm)*(h.eta*vm+lm));
    float pM=ggxDensity(h.shadingNormal,m,alpha)*introSmithGGXG1(nv,alpha)*vm/nv;
    return (1-pSpec)*h.transmission*pM*jac;
}

// The discrete transmission mass never enters the solid-angle density.
// A stratified primary samples one lobe with unit probability.
float surfacePdf(IntroHit h,float3 V,float3 L,float alpha,float pSpec)
{
    if(dot(L,h.geoNormal)<0)return refractionPdf(h,V,L,alpha,pSpec);
    float coat=pSpec*coatProbability(h);
    float glossy=deltaInterface(h)?0:pSpec-coat;
    float mass=glossy+(1-pSpec)*(1-h.transmission);
    float density=mass>0 ? mass*continuationPdf(V,L,h.shadingNormal,alpha,glossy/mass) : 0;
    if(coat>0)density+=coat*continuationPdf(V,L,h.coatNormal,coatAlpha(h),1);
    return density;
}

struct SurfaceSample {
    float3 direction;
    float3 weight;
    float pdf;     // per steradian
    float mass;    // dimensionless, for delta events only
    uint kind;
};

// Only the diffuse proposal is replaced. Keep the conditional glossy density
// and every discrete mass unchanged. The guide is disabled for layered BSDFs.
float diffuseMixturePdf(float base,IntroHit h,float3 L,float specProbability,float guidePdf,float mixWeight){
    if(mixWeight<=0)return base;
    float diffuse=max(0.,dot(h.shadingNormal,L))/kIntroPi;
    return max(0.,base+(1-specProbability)*mixWeight*(guidePdf-diffuse));
}
SurfaceSample sampleSurface(IntroHit h,float3 V,float3 F0,SurfaceChoice c,
                            float3 L,float guidePdf,float guideMix)
{
    SurfaceSample s=(SurfaceSample)0;
    s.kind=c.kind;
    s.direction=L;
    if(c.kind==surfaceMirror){
        if(dot(L,h.geoNormal)<=0)return s;
        s.mass=c.pSpec*(1-coatProbability(h));
        if(s.mass>0)s.weight=interfaceFresnel(h,F0,saturate(dot(h.shadingNormal,V)))*
                             (coatTransmission(h,V,L)/s.mass);
        return s;
    }
    if(crossesSurface(c.kind)){
        // On TIR refract() returns zero. Reflection already carries the
        // full dielectric Fresnel term, so this proposal contributes zero.
        float p=(1-c.pSpec)*h.transmission;
        if(p<=0 || dot(L,h.geoNormal)>=0)return s;
        float nv=saturate(dot(h.shadingNormal,V));
        float vm=nv;
        float ratio=1;
        if(c.kind==surfaceGlass && !deltaInterface(h) && abs(h.eta-1)>1.e-6f) {
            float alpha=introAlpha(h);
            float nl=-dot(h.shadingNormal,L);
            if(nl<=0)return s;
            s.pdf=refractionPdf(h,V,L,alpha,c.pSpec);
            if(s.pdf<=0)return s;
            vm=abs(dot(V,unitOrZero(h.eta*V+L)));
            ratio=introSmithGGXG2OverG1v(alpha,nv,nl);
        }else s.mass=p;
        float3 F=interfaceFresnel(h,F0,vm);
        float eta2=c.kind==surfaceGlass ? h.eta*h.eta : 1;
        float3 tint=c.kind==surfaceGlass && !h.frontFace ? float3(1) : h.albedo;
        s.weight=tint*(1-h.metallic)*(1-F)*(h.transmission/p)*
                 (eta2*ratio*coatTransmission(h,V,L));
        return s;
    }
    if(dot(L,h.geoNormal)<=0 || dot(L,h.shadingNormal)<=0)return s;
    float3 d,g;
    introLobes(h,F0,V,L,introAlpha(h),d,g);
    s.pdf=surfacePdf(h,V,L,introAlpha(h),c.pSpec);
    s.pdf=diffuseMixturePdf(s.pdf,h,L,c.pSpec,guidePdf,guideMix);
    if(s.pdf>0)s.weight=(c.stratified?(reflectsSurface(c.kind)?g:d):d+g)/s.pdf;
    return s;
}

SurfaceSample scatterSurface(IntroHit h,float3 V,float3 f0,float pSpec,float2 u,inout IntroRng rng)
{
    SurfaceChoice choice=chooseSurface(h,pSpec,false,false,rng);
    float3 l=introLobeDirection(h,V,choice.kind,u);
    return sampleSurface(h,V,f0,choice,l,0,0);
}

float3 introSunDirection(float radius,inout IntroRng rng)
{
    float3 center=normalize(introConst.sunDirection.xyz);
    if(radius>0) return introSampleSunCone(center,radius,introRngNext2(rng));
    return center;
}

float3 introEmitterRadiance(IntroEmissiveLight e, uint tri, float2 bary)
{
    if(!introAcceptAlphaTest(e.meta.x,tri,bary,float3(0),0,1u)) return 0;
    float3 emitted=e.emissive.xyz;
    int tex=introMaterials[e.meta.x].textureIndices1.x;
    if(tex>=0 && vtSlot(uint(tex))<materialTextureCount()){
        float2 uv=rtInterpolateUV(introInstances[e.meta.x],tri,bary,introVertexArena,introIndexArena);
        emitted*=rayTexel(tex,uv,(RayFootprint)0).rgb;
    }
    return emitted;
}
