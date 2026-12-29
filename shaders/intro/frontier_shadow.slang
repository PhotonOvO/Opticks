// Analytic lights have no finite emitter to hit by continuing the path.
// Use a straight connection with ordered dielectric crossings. Finite emitters
// and environment MIS retain hard visibility so a refracted emitter path is
// not also integrated as a straight shadow connection.
float3 traceAnalyticShadow(float3 origin,float3 dir,float tmin,float tmax,MediumStack media,bool directional,out bool transmitted)
{
    transmitted=false;
#ifdef FRONTIER_SIMPLE_OPAQUE
    return introTraceVisibility(origin,dir,tmin,tmax) ? 1 : 0;
#else
    if((uint(introConst.sunColor.w)&65536u)==0)
        return introTraceVisibility(origin,dir,tmin,tmax) ? 1 : 0;
    // Geometry uses the direct segment. Propagate the optical direction
    // separately: the exiting Fresnel angle of a slab is its *internal*
    // angle, and the critical-angle test must use that same direction.
    float3 opticalDirection=dir;
#ifdef FRONTIER_HYBRID
    // The shadow segment is only a proposal. At a smooth interface
    // its propagated direction must still intersect the emitter.
    // Use the cone of the directional source and the positional ray
    // tolerance for punctual sources, in squared chord distance.
    float spread2=0;
#endif
    float3 attenuation=1;
    float previous=0;
    [loop] for(uint step=0;step<24;++step){
        if(tmin>=tmax)return attenuation;
        FrontierIntersection x=traceIntersection(origin,dir,1u,tmin,tmax);
        if(x.instance==0xffffffffu){
#ifdef FRONTIER_HYBRID
            if(transmitted){
                float3 deviation=opticalDirection-dir;
                float aperture=max(1.e-5f,introConst.params1.y/max(tmax,.001f));
                if(directional && abs(introConst.params3.z)>0){
                    deviation=opticalDirection-normalize(introConst.sunDirection.xyz);
                    aperture=2.f*sin(.5f*abs(introConst.params3.z))+1.e-5f;
                }
                if(dot(deviation,deviation)>aperture*aperture+spread2)return 0;
            }
#endif
            return attenuation*mediumTransmittance(media,tmax-previous);
        }
        RTInstance inst=introInstances[x.instance];
        if(inst.emissive.w<=0)return 0;
        attenuation*=mediumTransmittance(media,x.t-previous);
        RTMaterialData mat=introMaterials[x.instance];
        float2 uv=rtInterpolateUV(inst,x.primitive,x.bary,introVertexArena,introIndexArena);
        RayFootprint g=(RayFootprint)0;
        float transmission=inst.emissive.w*layerSample(mat.layerTextures.x,uv,g).r;
        if(transmission<=0)return 0;
        transmitted=true;
        IntroHit h=(IntroHit)0;
        h.instance=x.instance;
        h.ior=max(1.f,mat.optical.z);
        h.thickness=mat.optical.w*layerSample(mat.layerTextures.w,uv,g).g;
        float3 n=introTriangleGeoNormal(inst,x.primitive,dir);
        h.frontFace=dot(dir,n)<0;
        h.eta=1/h.ior;
        setInterface(h,media);
#ifdef FRONTIER_HYBRID
        // Oriented glass faces in imported scenes may describe the two
        // sides of a pane without a volume texture. Their refractions
        // cancel for a parallel slab. Do not push a fictitious absorber.
        // Sheet transmission is integrated at the sampled surface by
        // generateShadows. A straight NEE term would count it twice.
        if(h.thickness<=0 && h.ior>1.00001f)return 0;
        float rough=mat.pbrFactors.y*layerSample(mat.textureIndices0.z,uv,g).g;
        float spread=rough*rough*abs(1.f-h.eta);
        spread2+=spread*spread;
#endif
        float cosine=abs(dot(opticalDirection,n));
        float f=dielectricFresnel(cosine,h.eta);
#ifndef FRONTIER_HYBRID
        if(h.thickness>0)
#endif
        {
            float3 normal=dot(opticalDirection,n)<0?n:-n;
            opticalDirection=refract(opticalDirection,normal,h.eta);
            if(dot(opticalDirection,opticalDirection)<.5)return 0;
        }
        float coat=mat.optical.x*layerSample(mat.layerTextures.y,uv,g).r;
        float layer=1-coat*introSchlickFresnel(float3(.04),cosine).x;
        float metal=mat.pbrFactors.x*layerSample(mat.textureIndices0.z,uv,g).b;
        attenuation*=(1-f)*(1-metal)*transmission*layer;
        if(h.frontFace || h.thickness<=0)
            attenuation*=mat.baseColorFactor.rgb*layerSample(mat.textureIndices0.x,uv,g).rgb;
        if(!any(attenuation>0) || !crossInterface(media,h))return 0;
        previous=x.t;
        tmin=asfloat(asuint(x.t)+1u);
    }
    return 0; // conservative on overflow
#endif
}

float3 analyticShadow(float3 origin,float3 dir,float tmin,float tmax,MediumStack media)
{
    bool transmitted;
    return traceAnalyticShadow(origin,dir,tmin,tmax,media,false,transmitted);
}
