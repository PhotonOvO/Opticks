#ifndef OPTICKS_FRONTIER_LAMPS
#define OPTICKS_FRONTIER_LAMPS

// A row of the local depth tile border describes a small upright emitter.
// Clip the view ray to the closest visible section of its baked profile.
float3 lampProfileSample(int2 tile, float3 p, float3 ray, float halfHeight, float radius)
{
    float radialSq = dot(p.xz, p.xz);
    float a = max(1e-9, dot(ray.xz, ray.xz));
    float b = dot(p.xz, ray.xz);
    float closestSq = max(0.0, radialSq - b * b / a);
    if(closestSq > radius * radius) return 0;
    float invY = (ray.y < 0 ? -1.0 : 1.0) / max(1e-7, abs(ray.y));
    float height = 2.0 * halfHeight / 16.0;
    float nearest = 1e8;
    int hit = -1;
    [loop]
    for(int i = 0; i < 16; ++i)
    {
        float y = -halfHeight + i * height;
        float2 t = (float2(y, y + height) - p.y) * invY;
        float start = max(0.0, min(t.x, t.y));
        float end = max(t.x, t.y);
        if(end < start || start >= nearest) continue;
        float r = readLocalDepth(tile + int2(8 + 2 * i, 0)).x;
        if(r <= 0 || closestSq > r * r) continue;
        float span = sqrt(max(0.0, (r * r - closestSq) / a));
        float enter = max(start, -b / a - span);
        if(enter <= min(end, -b / a + span) && enter < nearest)
        {
            nearest = enter;
            hit = i;
        }
    }
    if(hit < 0) return 0;
    return readLocalDepth(tile + int2(9 + 2 * hit, 0));
}

float3 enclosedLamp(int2 tile, float3 relative, float3 ray, float halfHeight, float3 world)
{
    float3 p = relative - (readLocalDepth(tile + int2(4, 0)) - 0.5);
    if(any(-p > readLocalDepth(tile + int2(5, 0)) + 0.002) ||
       any( p > readLocalDepth(tile + int2(6, 0)) + 0.002)) return 0;

    // A distant bulb can be narrower than one pixel. Integrate its footprint
    // before temporal clipping, only on the housing close to the bulb.
    float radius = readLocalDepth(tile + int2(7, 0)).x;
    float2 scale = abs(float2(camera.projection[0][0], camera.projection[1][1]));
    float depth = abs(camera.projection[3][3]) > 0.5 ? 1.0 : computeViewDepth(world - p);
    float2 footprint = (2.0 * depth) / max(scale * lightCoarseCulling.screenTileInfo.xy, 1e-5);
    float bound = length(float2(radius, halfHeight)) + 0.5 * length(footprint);
    float3 nearest = p + ray * max(0.0, -dot(ray, p));
    if(dot(nearest, nearest) > bound * bound) return 0;
    float3 dx = lightCoarseCulling.cameraRight.xyz * footprint.x;
    float3 dy = lightCoarseCulling.cameraUp.xyz * footprint.y;
    float3 sum = 0;
    [loop]
    for(int i = 0; i < 16; ++i)
    {
        float2 offset = (float2(i & 3, i >> 2) - 1.5) * 0.25;
        sum += lampProfileSample(tile, p + offset.x * dx + offset.y * dy, ray, halfHeight, radius);
    }
    return sum / 16.0;
}

float3 lampTransmission(float2 uv, float3 world, float3 ray)
{
    int size = int(lightCoarseCulling.lightCountInfo.z);
    if(size < 40) return 0;
    bool clustered = lightCoarseCulling.debugInfo.w > 0.5;
    uint cluster = computeClusterId(uv, computeViewDepth(world));
    uint count = 0;
    if(clustered)
    {
        count = clusterLightCounts[cluster];
        clustered = (count & LClusterOverflowBit) == 0;
    }
    count = clustered ? min(count & LClusterCountMask, LMaxLightsPerCluster)
                      : min(uint(clusteredLight.clusterZAndLightInfo.z), 256u);
    [loop]
    for(uint i = 0; i < count; ++i)
    {
        uint index = i;
        if(clustered)
        {
            uint entry = clusterLightIndices[cluster * LMaxLightsPerCluster + i];
            if((entry & LClusterLightTypeSpotBit) != 0u) continue;
            index = entry & LClusterLightIndexMask;
            if(index >= 256u) continue;
        }
        float3 pos = decodeRasterLight(pointLightBuffer[index]).positionOrDirection;
        float3 relative = world - pos;
        if(dot(relative, relative) > 1.0) continue;
        int2 tile = int2(index & 15u, index >> 4) * size;
        float3 profile = readLocalDepth(tile + int2(3, 0));
        if(profile.x != 1 || profile.y != 16 || profile.z <= 0) continue;
        float3 origin = readLocalDepth(tile) - readLocalDepth(tile + int2(1, 0));
        if(any(abs(origin - pos) > max(0.002, abs(origin) * 0.0006))) continue;
        float3 emission = enclosedLamp(tile, relative, ray, profile.z, world);
        if(any(emission > 0)) return emission;
    }
    return 0;
}
#endif
