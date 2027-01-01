#pragma once

// Geometry normals are normalized after the skin/model transform.
// The Android raster LOD stream stores signed octahedral coordinates.
float3 rasterVertexNormal(float3 value)
{
#ifdef MGIP_OCT_VERTEX_NORMAL
    float3 n = float3(value.xy, 1.0 - abs(value.x) - abs(value.y));
    float t = max(-n.z, 0.0);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return n;
#else
    return value;
#endif
}
