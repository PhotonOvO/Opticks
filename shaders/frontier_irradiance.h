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

// Four optional, world-anchored captures follow the diffuse volume. The
// columns store sky transport, solar transport, local light and radial depth.
float3 localCaptureTap(int row, int column, float3 dir, float lod)
{
    float3 oct = dir / max(1e-6, dot(abs(dir), float3(1)));
    if(oct.z < 0)
        oct.xy = (1.0 - abs(oct.yx)) * float2(oct.x < 0 ? -1 : 1, oct.y < 0 ? -1 : 1);
    // Clamp to the last texel center of the coarser trilinear level.
    float inset = 0.5 * exp2(ceil(lod)) / 256.0;
    float2 uv = clamp(oct.xy * 0.5 + 0.5, inset, 1.0 - inset);
    uv = (uv + float2(column, row + 4)) * float2(0.25, 0.125);
    return getBindlessTexture(kStaticIrradianceIndex).SampleLevel(uv, lod).rgb;
}

float4 localCapture(float3 world, float3 ray, float roughness, bool window, float3 sky)
{
    if(lightCoarseCulling.lightCountInfo.w < 1.5) return 0;
    float3 meta = staticProbeLoad(int2(0), 59);
    if(meta.y != 1 || meta.z != 256) return 0;
    int count = clamp(int(meta.x), 0, 4);
    float3 sum = 0;
    float total = 0;
    [loop]
    for(int i = 0; i < count; ++i)
    {
        int2 tile = int2(i * 8, 0);
        float3 orientation = staticProbeLoad(tile, 56);
        if(orientation.z != (window ? 1 : 2)) continue;
        float3 center = staticProbeLoad(tile, 54) - staticProbeLoad(tile, 55);
        float3 forward = normalize(float3(orientation.x * 2 - 1, 0, orientation.y * 2 - 1));
        float3 tangent = float3(-forward.z, 0, forward.x);
        float3 extent = staticProbeLoad(tile, 57);
        float3 rel = world - center;
        float3 p = float3(dot(rel, tangent), rel.y, dot(rel, forward));
        float3 edge = abs(p) / max(0.0001, extent);
        float weight = 1.0 - smoothstep(0.82, 1.0, max(edge.x, max(edge.y, edge.z)));
        if(weight <= 0.0) continue;
        float3 d = float3(dot(ray, tangent), ray.y, dot(ray, forward));
        if(window && d.z <= 0.0) continue;
        float3 offset = rel - forward * staticProbeLoad(tile, 58).x;
        float3 t = (extent - sign(d) * p) / max(abs(d), 1e-5);
        float distance = min(t.x, min(t.y, t.z));
        if(window)
        {
            // The influence box bounds the pane, not the room. Start the
            // projection inside, then refine with the captured radial depth.
            distance = max(2.0, 2.0 * length(offset));
            weight *= smoothstep(0.05, 0.3, d.z);
        }
        float3 sampleDir = offset + ray * distance;
        float depth = localCaptureTap(i, 3, sampleDir, 1.0).x;
        float along = dot(offset, ray);
        float discr = depth * depth - dot(offset, offset) + along * along;
        float corrected = sqrt(max(0.0, discr)) - along;
        if(discr > 0.0 && corrected > 0.05 && depth < 31.5)
            sampleDir = offset + ray * corrected;
        float mip = min(5.0, log2(1.0 + 32.0 * roughness * roughness));
        float3 bounced = localCaptureTap(i, 0, sampleDir, mip) * sky;
        float3 sun = staticProbeLoad(int2(0), 62) * 2.0 - 1.0;
        if(dot(normalize(sun), lighting.light.lightDirectionAndShadowStrength.xyz) > 0.9999)
            bounced += localCaptureTap(i, 1, sampleDir, mip) * lighting.light.lightColorAndNormalBias.rgb;
        if(lightCoarseCulling.lightCountInfo.x + lightCoarseCulling.lightCountInfo.y > 0)
            bounced += localCaptureTap(i, 2, sampleDir, mip);
        float miss = localCaptureTap(i, 3, sampleDir, mip).y;
        if(miss > 0 && lighting.light.iblParams.x > 0.5)
            bounced += miss * sampleEquirectEnvironment(ray, roughness * lighting.light.iblParams.z)
                           * lighting.light.iblParams.y;
        sum += weight * bounced;
        total += weight;
    }
    return float4(sum / max(total, 1e-6), saturate(total));
}
#endif
