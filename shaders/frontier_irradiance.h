#ifndef OPTICKS_FRONTIER_IRRADIANCE
#define OPTICKS_FRONTIER_IRRADIANCE

// Static 32 x 16 x 32 volume produced by tools/frontier_probes.py.
// Each 8 x 8 tile has 6 x 6 directional distance moments followed by
// hemispherical transport coefficients in +X +Y +Z -X -Y -Z order.
struct StaticIrradiance
{
    float3 skyTransfer;
    float3 bounce;
    float3 reflectionVisibility;
    float coverage;
};

float3 staticProbeLoad(int2 tile, int offset)
{
    return combinedTextureLoad(getBindlessTexture(kStaticIrradianceIndex),
        int3(tile + int2(offset & 7, offset >> 3), 0)).rgb;
}

float3 staticHemisphere(int2 tile, int first, float3 dir)
{
    float3 weights = dir * dir;
    return weights.x * staticProbeLoad(tile, first + (dir.x < 0 ? 3 : 0))
         + weights.y * staticProbeLoad(tile, first + (dir.y < 0 ? 4 : 1))
         + weights.z * staticProbeLoad(tile, first + (dir.z < 0 ? 5 : 2));
}

float staticVisibility(int2 tile, float3 delta, float spacing)
{
    float d = length(delta);
    float3 oct = delta / max(1e-5, dot(abs(delta), float3(1)));
    if(oct.z < 0.0)
        oct.xy = (1.0 - abs(oct.yx)) * float2(oct.x < 0 ? -1 : 1, oct.y < 0 ? -1 : 1);
    int2 pos = min(int2(saturate(oct.xy * 0.5 + 0.5) * 6), int2(5));
    float2 moments = staticProbeLoad(tile, pos.x + 6 * pos.y).xy;
    float variance = max(moments.y - moments.x * moments.x, 0.0001 * spacing * spacing);
    float excess = max(d - moments.x - 0.05 * spacing, 0.0);
    float visibility = variance / (variance + excess * excess);
    return visibility * visibility * visibility;
}

StaticIrradiance sampleStaticIrradiance(float3 world, float3 normal, float3 reflection)
{
    StaticIrradiance field = (StaticIrradiance)0;
    if(lightCoarseCulling.lightCountInfo.w < 0.5) return field;
    float3 info = staticProbeLoad(int2(0), 63);
    if(info.x != 1 || info.y <= 0) return field;
    float3 origin = staticProbeLoad(int2(0), 60) - staticProbeLoad(int2(0), 61);
    float3 grid = (world - origin) / info.y + normal * 0.12;
    float3 edge = min(grid, float3(31, 15, 31) - grid);
    field.coverage = smoothstep(0, 1, min(edge.x, min(edge.y, edge.z)));
    if(field.coverage <= 0) return field;
    float3 bakedSun = normalize(staticProbeLoad(int2(0), 62) * 2 - 1);
    float3 solar = dot(bakedSun, lighting.light.lightDirectionAndShadowStrength.xyz) > 0.9999
                 ? lighting.light.lightColorAndNormalBias.rgb : float3(0);
    bool local = lightCoarseCulling.lightCountInfo.x + lightCoarseCulling.lightCountInfo.y > 0;
    int3 cell = int3(floor(grid));
    float3 f = frac(grid);
    float total = 0;
    [loop]
    for(int i = 0; i < 8; ++i)
    {
        int3 bit = int3(i & 1, (i >> 1) & 1, i >> 2);
        int3 id = cell + bit;
        int linearIndex = id.x + 32 * (id.y + 16 * id.z);
        int2 tile = 8 * int2(linearIndex & 127, linearIndex >> 7);
        float3 delta = (grid - float3(id)) * info.y;
        float3 tri = lerp(1.0 - f, f, float3(bit));
        float facing = saturate(0.5 - 0.5 * dot(normal, delta) / max(length(delta), 1e-5));
        float w = tri.x * tri.y * tri.z * (facing * facing + 0.01);
        w *= staticVisibility(tile, delta, info.y);
        if(w < 1e-6) continue;
        field.skyTransfer += w * staticHemisphere(tile, 36, normal);
        field.reflectionVisibility += w * staticHemisphere(tile, 36, reflection);
        field.bounce += w * solar * staticHemisphere(tile, 42, normal);
        if(local) field.bounce += w * staticHemisphere(tile, 48, normal);
        total += w;
    }
    if(total <= 0) field.coverage = 0;
    float inv = rcp(max(total, 1e-6));
    field.skyTransfer *= inv;
    field.reflectionVisibility *= inv;
    field.bounce *= inv;
    return field;
}
#endif
