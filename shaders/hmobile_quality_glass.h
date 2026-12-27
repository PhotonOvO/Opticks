// Forward glass uses a paired probe atlas. Its alpha represents the absorbed
// fraction. The framebuffer underneath supplies direct transmission.
float3 glassPanorama(uint index,float3 d,float3 p)
{
    bool street=length(p-float3(-7,2.5,-7))<length(p-float3(-19,2.5,8));
    float3 center=street?float3(-7,2.5,-7):float3(-19,2.5,8);
    float3 extent=street?float3(10,9,14):float3(12,9,13);
    float3 q=clamp(p-center,-extent*.95,extent*.95);
    float3 dist=(extent-sign(d)*q)/max(abs(d),1e-5);
    float3 rd=normalize(q+d*min(min(dist.x,dist.y),dist.z));
    float2 uv=float2(atan2(rd.z,rd.x)/6.283185+.5,.5-asin(clamp(rd.y,-1.,1.))/3.141593);
    uv.y=(clamp(uv.y,.005,.995)+(street?1.:0.))*.5;
    float3 compressed=getBindlessTexture(index).SampleLevel(uv,1.1).rgb;
    return compressed/max(1.-compressed,.06);
}
float4 bistroGlass(float3 p,float3 normal,uint index,float absorption,float probeWeight)
{
    float3 v=normalize(camera.cameraPosition-p);
    float3 n=normalize(normal);
    if(dot(n,v)<0) n=-n;
    // Multiple pane interfaces raise front-facing reflectance.
    float f=.115+.885*pow(1.-saturate(dot(n,v)),5.);
    float3 reflection=glassPanorama(index,reflect(-v,n),p);
    float3 transmission=glassPanorama(index,refract(-v,n,1./1.5),p);
    float a=f+(1.-f)*absorption;
    float3 tinted=lerp(float3(.018,.036,.045),transmission*float3(.5,.68,.75),.32);
    return float4((reflection*f*probeWeight+tinted*(1.-f)*absorption)/max(a,.04),a);
}
