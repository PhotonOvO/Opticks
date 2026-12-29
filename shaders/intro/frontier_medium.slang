#ifndef FRONTIER_MEDIUM_SLANG
#define FRONTIER_MEDIUM_SLANG

// One entry per unclosed boundary. The transport budget bounds the required
// depth. Store identity only; IOR and absorption live in the material table.
#ifdef FRONTIER_HYBRID
static const uint maxMedia=4;
#else
static const uint maxMedia=12;
#endif
struct MediumStack {
    uint count;
    uint ids[maxMedia];
};

float mediumIor(MediumStack media,uint count)
{
    if(!count)return 1;
    return introMaterials[media.ids[count-1]].optical.z;
}

float3 mediumTransmittance(MediumStack media,float meters)
{
    if(!media.count)return 1;
    return exp(-introMaterials[media.ids[media.count-1]].sigma.rgb*max(0.f,meters));
}

void setInterface(inout IntroHit h,MediumStack media)
{
    if(h.thickness<=0)return;
    float from=mediumIor(media,media.count);
    if(h.frontFace)h.eta=from/h.ior;
    else {
        // An initial back face can occur for a camera inside a solid.
        float to=media.count ? mediumIor(media,media.count-1) : 1;
        h.eta=h.ior/to;
    }
}

// Only a transmitted event crosses an interface. A reflected or TIR path
// retains the medium on its incident side.
bool crossInterface(inout MediumStack media, IntroHit h)
{
    if(h.thickness<=0)return true;
    if(h.frontFace){
        if(media.count>=maxMedia)return false;
        media.ids[media.count++]=h.instance;
    }else if(media.count){
        // Split primitives can carry identical media with different instance
        // identifiers. Do not pop an unrelated layer on a malformed overlap.
        if(media.ids[media.count-1]!=h.instance &&
           abs(mediumIor(media,media.count)-h.ior)>.0001)return false;
        --media.count;
    }
    return true;
}

float dielectricFresnel(float cosine,float eta)
{
    float ci=saturate(cosine);
    if(abs(eta-1)<1.e-6f)return 0;
    float s2=eta*eta*max(0.f,1-ci*ci);
    if(s2>=1)return 1;
    float ct=sqrt(1-s2);
    float rs=(eta*ci-ct)/max(eta*ci+ct,1.e-8f);
    float rp=(ci-eta*ct)/max(ci+eta*ct,1.e-8f);
    return .5*(rs*rs+rp*rp);
}

float3 interfaceFresnel(IntroHit h,float3 f0,float cosine)
{
    if(h.thickness>0)return lerp(float3(dielectricFresnel(cosine,h.eta)),
                                  introSchlickFresnel(h.albedo,cosine),h.metallic);
    // glTF SpecularGlossiness is imported as a tinted high-IOR
    // dielectric by Blender. Tint multiplies the entire Fresnel curve.
    // Schlick's white grazing limit would erase even a black tint.
    if(h.specGloss)
        return f0*dielectricFresnel(cosine,1.f/1000.f);
    return introSchlickFresnel(f0,cosine);
}

float coatProbability(IntroHit h) { return h.coat/(1+h.coat); }
float coatAlpha(IntroHit h) { return max(.002f,h.coatRoughness*h.coatRoughness); }
float coatTransmission(IntroHit h,float3 V,float3 L)
{
    if(h.coat<=0)return 1;
    float c=min(abs(dot(h.coatNormal,V)),abs(dot(h.coatNormal,L)));
    return 1-h.coat*introSchlickFresnel(float3(.04),c).x;
}

bool deltaInterface(IntroHit h)
{
#ifdef FRONTIER_HYBRID
    // An ideal specular event has discrete mass, not a finite NEE density.
    if(h.roughness==0)return true;
#endif
    return h.thickness>0 && h.roughness<=.04501;
}
#endif
