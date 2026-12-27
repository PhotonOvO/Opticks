// Bistro's two ray-baked local panoramas and radial shadow atlas are bundled
// with the quality build. The default tile pipeline never reads these slots.
float3 bistroProbe(float3 p, float3 r, float roughness, float3 sky)
{
    float3 result = sky;
    [unroll] for (int i=0;i<2;++i)
    {
        float3 center = i==0 ? float3(-19,2.5,8) : float3(-7,2.5,-7);
        float3 extent = i==0 ? float3(12,9,13) : float3(10,9,14);
        float3 q = p-center;
        float3 edge = abs(q)/extent;
        float weight = 1-smoothstep(.64,1.,max(max(edge.x,edge.y),edge.z));
        if (weight>0)
        {
            float3 t = (extent-sign(r)*q)/max(abs(r),1e-5);
            float2 uv = directionToEquirectUv(q+r*min(t.x,min(t.y,t.z)));
            float mip = clamp(roughness*8.0,.35,8.0);
            float3 incoming = i==0 ? getBindlessTexture(kSSRTextureIndex).SampleLevel(uv,mip).rgb :
                getBindlessTexture(kDDGIIrradianceAtlasIndex).SampleLevel(uv,mip).rgb;
            result = lerp(result,min(incoming,12.),weight*.88);
        }
    }
    return result;
}

float bistroLightVisibility(uint id, float3 source, float3 pos, float3 n)
{
    if (id>=256u) return 1;
    int2 tile = int2(id%16u,id/16u)*128;
    float3 baked = combinedTextureLoad(getBindlessTexture(kDDGIDepthAtlasIndex),int3(tile,0)).xyz;
    if (distance(source,baked)>.045) return 1; // moved or reordered light
    float3 v = pos+n*.018-source;
    float len = max(length(v),.001);
    float2 uv = flaxOctahedralEncode(v/len)*.5+.5;
    float2 tc = uv*128-.5;
    float2 f = frac(tc);
    float vis=0;
    [unroll] for(int j=0;j<4;j++)
    {
        int2 d=int2(j&1,j>>1);
        int2 xy=clamp(int2(floor(tc))+d,int2(0),int2(127));
        // Texel zero contains the source position rather than depth.
        if (all(xy==int2(0,0))) xy.x=1;
        float3 z=combinedTextureLoad(getBindlessTexture(kDDGIDepthAtlasIndex),int3(tile+xy,0)).xyz;
        float w=(d.x==0?1-f.x:f.x)*(d.y==0?1-f.y:f.y);
        float receiver=len-.024-len*.018;
        float tap=smoothstep(-.025,.025,z.x-receiver);
        // Only cafe lights carry an area-averaged housing shadow (G)
        // and the depth beyond it (B). Keep contact detail at the source.
        if (z.z>0.)
        {
            float soft=(1.-z.y)*smoothstep(-.025,.025,z.z-receiver);
            tap=lerp(tap,soft,smoothstep(.16,.68,len));
        }
        vis+=w*tap;
    }
    return lerp(.08,1.,vis);
}

// Compare before filtering. Gather order is lower left, lower right,
// upper right, upper left in framebuffer coordinates.
float qualityVisibility(int layer, float2 uv, float depth, float texel)
{
    float2 f = frac(uv / texel - .5);
    float4 visibility = float4(depth >= shadowMap.GatherRed(float3(uv,layer)));
    return lerp(lerp(visibility.w, visibility.z, f.x),
                lerp(visibility.x, visibility.y, f.x), f.y);
}

// The sample grid is anchored to shadow texels. Each gather contains two
// adjacent columns in lower-left, lower-right, upper-right, upper-left order.
float4 shadowWeights(float2 x, float2 y)
{
    return x.xyyx * y.yyxx;
}

float4 shadowKernel(float4 d, float invRadius)
{
    float4 q = d * invRadius;
    float4 w = saturate(1. - q*q);
    return w*w;
}

float qualityPenumbra(int layer, float2 uv, float depth, float texel, float worldTexel, float invRange)
{
    // Estimate blocker separation from actual depths, never from a filtered
    // depth across a silhouette. Weights vanish smoothly at the footprint edge.
    const float2 pos = uv / texel - .5;
    const float2 center = (floor(pos) + 1.) * texel;
    const float2 f = frac(pos);
    const float4 dx = float4(-1.,0.,1.,2.) - f.x;
    const float4 dy = float4(-1.,0.,1.,2.) - f.y;
    const float4 bx = shadowKernel(dx, .5);
    const float4 by = shadowKernel(dy, .5);
    // Angular radius of the sun, adjusted for the softer edge of the
    // squared kernel relative to a uniformly illuminated disk.
    const float scale = .0062 / max(invRange * worldTexel, 1.e-9);
    float separation = 0., coverage = 0.;
    // Expand the fixed gather grid in Slang. This keeps the inner masks
    // in constant slots and removes the four inner cells from the outer ring.
    float4 occlusion[4];
    [ForceUnroll] for (int i = 0; i < 4; ++i)
    {
        float2 delta = float2((i & 1)*2-1, (i >> 1)*2-1);
        float4 z = shadowMap.GatherRed(float3(center + delta*texel, layer));
        float4 w = shadowWeights((i & 1) ? bx.zw : bx.xy, (i & 2) ? by.zw : by.xy);
        occlusion[i] = float4(z > depth);
        coverage += dot(w, occlusion[i]);
        separation += dot(w, clamp((z-depth)*scale, 0., 4.));
    }
    if (coverage <= 0.) return 1.;

    // Use the same inner taps for contact shadows. A vanishing blocker
    // cannot switch the entire kernel to a wide penumbra in one step.
    // Combine reconstruction and penumbra variances. Adding radii
    // directly softens even the fine gaps in nearby canopy shadows.
    float penumbra = separation / max(coverage, .35);
    float radius = min(4., sqrt(1.4*1.4 + penumbra*penumbra));
    float invRadius = rcp(radius);
    float4 wx = shadowKernel(dx, invRadius);
    float4 wy = shadowKernel(dy, invRadius);
    float total = 0.;
    [ForceUnroll] for (int k = 0; k < 4; ++k)
        total += dot(shadowWeights((k & 1) ? wx.zw : wx.xy, (k & 2) ? wy.zw : wy.xy), occlusion[k]);
    float sumX = dot(wx,float4(1.)), sumY = dot(wy,float4(1.));
    if (radius > 2.)
    {
        // Complete the 8x8 footprint only for detached shadows. The outer
        // ring starts at zero weight. No rotation or screen-space noise.
        float4 ax = shadowKernel(dx + float4(-2.,-2.,2.,2.), invRadius);
        float4 ay = shadowKernel(dy + float4(-2.,-2.,2.,2.), invRadius);
        sumX += dot(ax,float4(1.));
        sumY += dot(ay,float4(1.));
        [ForceUnroll] for (int y = 0; y < 4; ++y)
        {
            [ForceUnroll] for (int x = 0; x < 4; ++x)
            {
                if (x == 0 || x == 3 || y == 0 || y == 3)
                {
                    float2 u = x==0 ? ax.xy : x==1 ? wx.xy : x==2 ? wx.zw : ax.zw;
                    float2 v = y==0 ? ay.xy : y==1 ? wy.xy : y==2 ? wy.zw : ay.zw;
                    float2 tap = center + (float2(x,y)*2.-3.)*texel;
                    float4 z = shadowMap.GatherRed(float3(tap,layer));
                    total += dot(shadowWeights(u,v), float4(z > depth));
                }
            }
        }
    }
    return saturate(1. - total / (sumX * sumY));
}

static const int kBistroAerialSteps = 10;

// Keep the fast path free of per-tap cascade tests and fallback projections.
// Both paths evaluate exactly the same density and shadow samples.
float3 bistroIntegrate(float3 eye, float3 dir, float stepM, float3 origin,
                       float3 stepClip, float texel, float margin, bool inside)
{
    float trans=1.;
    float skyWeight=0., sunWeight=0.;
    [unroll] for(int i=0;i<kBistroAerialSteps;i++)
    {
        float distanceM=(i+.5)*stepM;
        float3 q=eye+dir*distanceM;
        float ds=.00125*smoothstep(0.,5.,distanceM)*exp(-.10*max(q.y-1.,-3.))*stepM;
        if(camera.shadowDirectionAndSlopeBias.y==1.)
            ds*=1.+3.5*smoothstep(30.,64.,-q.z);
        float3 clip=origin+stepClip*(i+.5);
        float sun=1.;
        if(inside || (max(abs(clip.x),abs(clip.y))<=margin && clip.z>0. && clip.z<1.))
            sun=qualityVisibility(1,demoNdcToFramebufferUv(clip.xy),clip.z+.0001,texel);
        else
        {
            float4 pr=projectCSMShadowCascade(q,2);
            if(pr.w>.5) sun=qualityVisibility(2,pr.xy,pr.z+.0001,texel);
        }
        float opacity=1.-exp(-ds);
        float weight=trans*opacity;
        skyWeight+=weight;
        sunWeight+=weight*sun;
        trans*=1.-opacity;
    }
    return float3(trans,skyWeight,sunWeight);
}

// Integrate single scattering with height falloff and shadowed sunlight.
float3 bistroAerial(float3 hdr,float3 p)
{
    float3 eye=camera.cameraPosition;
    float3 ray=p-eye;
    float lengthM=min(length(ray),110.);
    float3 dir=normalize(ray);
    float mu=dot(dir,normalize(lighting.light.lightDirectionAndShadowStrength.xyz));
    float phase=.64*rsqrt(max(.01,pow(max(1.36-1.2*mu,.01),3.)));
    float stepM=lengthM/float(kBistroAerialSteps);
    float3 origin=mul(lighting.light.worldToShadow[1],float4(eye,1.)).xyz;
    float3 stepClip=mul(lighting.light.worldToShadow[1],float4(dir*stepM,0.)).xyz;
    float texel=lighting.light.shadowMetrics.x;
    float margin=1.-12.*max(texel,1.e-7);
    // Orthographic projection is affine. If both sample centres are
    // inside the guarded box, all intermediate centres are inside too.
    float3 first=origin+stepClip*.5;
    float3 last=origin+stepClip*(kBistroAerialSteps-.5);
    const float guard=1.e-5;
    float3 weights;
    [branch] if(all(max(abs(first.xy),abs(last.xy))<margin-guard) &&
                min(first.z,last.z)>guard && max(first.z,last.z)<1.-guard)
        weights=bistroIntegrate(eye,dir,stepM,origin,stepClip,texel,margin,true);
    else
        weights=bistroIntegrate(eye,dir,stepM,origin,stepClip,texel,margin,false);
    float trans=weights.x, skyWeight=weights.y, sunWeight=weights.z;
    // Sky colour and the solar phase function are constant along this ray.
    return hdr*trans+skyWeight*float3(.23,.31,.42)+(phase*sunWeight)*float3(.32,.263,.18);
}
