// Sample a single orthographic capture. Distances are signed, in sphere radii.
// Clamp each lookup to its own tile, including its bilinear mip footprint.
void octaSample(float2 cell, float weight, float3 point, float3 ray,
                uint colorMap, uint surfaceMap, float lod, float border,
                inout float4 albedo, inout float4 normalDistance)
{
    float2 xz = float2(cell.x-cell.y, cell.x+cell.y-7.);
    float3 f = normalize(float3(xz.x,abs(xz.x)+abs(xz.y)-7.,xz.y));
    float3 r = normalize(float3(f.z,0.,-f.x));
    float3 u = cross(f,r);
    float inv = rcp(max(.15,dot(f,ray)));
    float t = -dot(f,point) * inv;
    float3 plane = point + t * ray;
    float2 uv = .5 + .5 * float2(dot(plane,r),-dot(plane,u));
    float2 at = (cell + clamp(uv,border,1.-border))*.125;
    float height = materialResources.textures[surfaceMap].SampleLevel(
        materialResources.sampler,at,lod).a * 2. - 1.;
    uv += .5 * height * inv * float2(dot(ray,r),-dot(ray,u));
    at = (cell + clamp(uv,border,1.-border))*.125;
    float4 color = materialResources.textures[colorMap].SampleLevel(materialResources.sampler,at,lod);
    float4 surface = materialResources.textures[surfaceMap].SampleLevel(materialResources.sampler,at,lod);
    weight *= color.a * (all(uv>=0.) && all(uv<=1.) ? 1. : 0.);
    albedo += weight * float4(color.rgb,1.);
    normalDistance += weight * float4(surface.rgb*2.-1.,t+(surface.a*2.-1.)*inv);
}

GBufferOutput octaSurface(VertexOutputMdi input, out float depth)
{
    const DrawUniformsStorage draw = drawData[input.drawIndex];
    uint colorMap = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.baseColorTextureIndex));
    uint surfaceMap = DEMO_NON_UNIFORM_RESOURCE_INDEX(uint(draw.metallicRoughnessTextureIndex));
    float3 eye = input.worldNormal;
    float3 point = input.worldTangent;
    float3 ray = normalize(eye-point);
    float2 cell = min(floor(input.uv),6.);
    float2 f = saturate(input.uv-cell);
    float2 step = f.x>f.y ? float2(1.,0.) : float2(0.,1.);
    float4 albedo = 0., surface = 0.;
    float lod = clamp(log2(80. * max(length(ddx(point)),length(ddy(point)))),0.,3.);
    float border = exp2(ceil(lod)) * (.5/160.);
    octaSample(cell,1.-max(f.x,f.y),point,ray,colorMap,surfaceMap,lod,border,albedo,surface);
    octaSample(cell+step,abs(f.x-f.y),point,ray,colorMap,surfaceMap,lod,border,albedo,surface);
    octaSample(cell+1.,min(f.x,f.y),point,ray,colorMap,surfaceMap,lod,border,albedo,surface);
    if (albedo.a < draw.alphaCutoff)
    {
        DEMO_DISCARD_FRAGMENT();
    }
    float inv = rcp(max(albedo.a,.001));
    float3 color = albedo.rgb * inv;
    float3 normal = normalize(mul((float3x3)draw.modelMatrix,surface.xyz));
    float radius = draw.roughnessFactor * 16.;
    float3 hit = point + ray * clamp(surface.w*inv,-1.,1.);
    float4 world = mul(draw.modelMatrix,float4((hit+float3(0.,1.,0.))*radius,1.));
    float4 clip = mul(camera.viewProjection,world);
    depth = saturate(clip.z/clip.w);
    GBufferOutput output;
    output.gbuffer0 = float4(color,.72);
    output.gbuffer1 = float4(encodeNormalOct(normal),0.,color.g>color.b*1.35 && color.g>.035 ? -1. : 1.);
    output.gbuffer2 = 0.;
    output.tileDepth = encodeTileDepth(depth);
    return output;
}
