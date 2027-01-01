#pragma once
// Turnip can preload a whole dynamically indexed UBO palette in the VS
// preamble, even for static meshes. Fetch only the actor's joints on demand.
// The single storage record preserves the current and previous mat4 arrays.
[[vk::binding(LBindSkinning, LSetScene)]]
StructuredBuffer<SkinningUniforms> skinning;
// SKN1: the non-normal-mapped actor stores four joint + 0.5*weight values
// in the tangent attribute. Static glTF tangent handedness is +/-1.
float3 previousSkinPosition(float3 position, float4 tangent)
{
    if (tangent.w > -2.0) return position;
    float4 lanes = float4(tangent.xyz, -tangent.w - 2.0);
    uint4 joint = uint4(lanes);
    float4 w = frac(lanes);
    w /= max(dot(w, float4(1.0)), 1e-6);
    float4 p = float4(position, 1.0);
    return mul(skinning[0].previousPalette[joint.x], p).xyz * w.x
         + mul(skinning[0].previousPalette[joint.y], p).xyz * w.y
         + mul(skinning[0].previousPalette[joint.z], p).xyz * w.z
         + mul(skinning[0].previousPalette[joint.w], p).xyz * w.w;
}

void skinVertex(inout float3 position, inout float3 normal, inout float4 tangent)
{
    if (tangent.w > -2.0) return;
    float4 lanes = float4(tangent.xyz, -tangent.w - 2.0);
    uint4 joint = uint4(lanes);
    float4 weight = frac(lanes);
    weight /= max(dot(weight, float4(1.0)), 1e-6);
    float4x4 skin = skinning[0].skinPalette[joint.x] * weight.x
                  + skinning[0].skinPalette[joint.y] * weight.y
                  + skinning[0].skinPalette[joint.z] * weight.z
                  + skinning[0].skinPalette[joint.w] * weight.w;
    position = mul(skin, float4(position, 1.0)).xyz;
    normal = normalize(mul(skin, float4(normal, 0.0)).xyz);
    float3 axis = abs(normal.y) < 0.95 ? float3(0,1,0) : float3(1,0,0);
    tangent = float4(normalize(cross(axis, normal)), 1.0);
}
