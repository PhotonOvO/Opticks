// Ground-level version of the three-view technique demonstrated at
// https://kvyverse.com/octahedral-tree-impostors. See tools/bistro_impostors.py.
// Only generated GroveOcta materials use this exact cutoff. The opaque pass
// and other alpha-tested materials retain their regular vertex attributes.
bool octaTree(DrawUniformsStorage draw)
{
    return draw.alphaMode == 1 && draw.alphaCutoff == .390625 &&
           draw.baseColorTextureIndex >= 0 && draw.metallicRoughnessTextureIndex >= 0;
}

VertexOutputMdi octaVertex(VertexInput v, uint index, DrawUniformsStorage draw)
{
    VertexOutputMdi result = (VertexOutputMdi)0;
    result.drawIndex = index;
    result.tangentW = -3.;
    if (v.normal.z < .99)
    {
        // Secondary-ray and shadow geometry is fixed in object space.
        result.position = float4(0., 0., -1., 1.);
        return result;
    }
    float radius = draw.roughnessFactor * 16.;
    float3 center = mul(draw.modelMatrix, float4(0.,radius,0.,1.)).xyz;
    float3 delta = camera.cameraPosition - center;
    float3x3 linear = (float3x3)draw.modelMatrix;
    // The tree generator uses a uniform instance scale and rotation.
    float3 eye = mul(delta,linear) / (dot(linear[0],linear[0]) * radius);
    float3 forward = normalize(eye);
    float3 right = normalize(float3(forward.z,0.,-forward.x));
    float3 up = cross(forward,right);
    float3 plane = v.position.x * right + (v.position.y-radius) * up;
    result.position = mul(camera.viewProjection, float4(center + mul(linear,plane),1.));
    result.worldNormal = eye;
    result.worldTangent = plane / radius;
    float2 p = eye.xz / (abs(eye.x)+abs(eye.z)+max(0.,-eye.y));
    result.uv = saturate(.5 + .5 * float2(p.x+p.y,p.y-p.x)) * 7.;
    return result;
}
