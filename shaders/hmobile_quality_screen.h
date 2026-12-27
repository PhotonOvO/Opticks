// MetalFX output and retained opaque inputs have different resolutions.
float qualityDepth(float2 uv, float2 size)
{
    int2 pixel = int2(clamp(floor(uv*size), 0., size-1.));
    return inTextureResources[kGBufferDepthIndex].Load(int3(pixel,0)).r;
}

float3 qualityScene(float2 uv)
{
    return getBindlessTexture(selectTemporalSceneColorIndex()).SampleLevel(saturate(uv),0).rgb;
}

float3 qualityComposite(float2 uv, float3 hdr)
{
    uint w,h;
    inTextureResources[kGBufferDepthIndex].GetDimensions(w,h);
    float2 size=float2(w,h);
    int2 xy=int2(clamp(floor(uv*size),0.,size-1.));
    float d=inTextureResources[kGBufferDepthIndex].Load(int3(xy,0)).r;
    if(d<.0001) return hdr;
    float z=linearizeViewZ(d);

    float4 packed=inTextureResources[kGBufferPackedNormalMaterialIndex].Load(int3(xy,0));
    if(packed.b<0.) return hdr; // Glass already has its own ray origin and specular term.


    // Focus at six metres. Use a short shutter and stop samples at depth edges.
    float2 motion=getBindlessTexture(kVelocityIndex).SampleLevel(uv,0).rg;
    motion*=min(.35,.004/max(length(motion),1e-6));
    float coc=min(3.,4.*abs(1./max(z,.1)-1./6.));
    float3 accum=hdr;
    float weight=1.;
    [unroll] for(int j=0;j<4;j++)
    {
        float a=2.399963*j;
        float2 tap=uv+motion*((j+.5)/4.-.5)+float2(cos(a),sin(a))*sqrt((j+.5)/4.)*coc*postProcess.params1.xy;
        float diff=abs(linearizeViewZ(qualityDepth(tap,size))-z);
        float k=1.-smoothstep(.025,.12,diff/z);
        accum+=qualityScene(tap)*k;
        weight+=k;
    }
    hdr=accum/weight;
    // Short-range diffusion in thin cloth and foliage. Reject background
    // taps, other materials and unrelated surfaces at depth discontinuities.
    if(packed.b<=1. && packed.a<0)
    {
        float3 sum=hdr, weights=1.;
        float radius=clamp(.009*abs(camera.projection[1][1])*size.y/z,1.,6.);
        [unroll] for(int k=0;k<4;k++)
        {
            float angle=2.399963*k;
            float r2=(k+.5)/4.;
            int2 loc=clamp(xy+int2(round(float2(cos(angle),sin(angle))*radius*sqrt(r2))),int2(0),int2(w,h)-1);
            if(inTextureResources[kGBufferPackedNormalMaterialIndex].Load(int3(loc,0)).a>=0) continue;
            float2 q=(float2(loc)+.5)/size;
            float tapDepth=inTextureResources[kGBufferDepthIndex].Load(int3(loc,0)).r;
            float dz=abs(z-linearizeViewZ(tapDepth));
            float3 kernel=exp(-r2*float3(2.,3.,5.))*(1.-smoothstep(.012,.05,dz));
            sum+=qualityScene(q)*kernel;
            weights+=kernel;
        }
        hdr=lerp(hdr,sum/weights,.48);
    }
    return hdr;
}
