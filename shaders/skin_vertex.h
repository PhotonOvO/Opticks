#pragma once
[[vk::binding(LBindSkinning, LSetScene)]]
ConstantBuffer<SkinningUniforms> skinning;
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
    return mul(skinning.previousPalette[joint.x], p).xyz * w.x
         + mul(skinning.previousPalette[joint.y], p).xyz * w.y
         + mul(skinning.previousPalette[joint.z], p).xyz * w.z
         + mul(skinning.previousPalette[joint.w], p).xyz * w.w;
}

void skinVertex(inout float3 position, inout float3 normal, inout float4 tangent)
{
    if (tangent.w > -2.0) return;
    float4 lanes = float4(tangent.xyz, -tangent.w - 2.0);
    uint4 joint = uint4(lanes);
    float4 weight = frac(lanes);
    weight /= max(dot(weight, float4(1.0)), 1e-6);
    float4x4 skin = skinning.skinPalette[joint.x] * weight.x
                  + skinning.skinPalette[joint.y] * weight.y
                  + skinning.skinPalette[joint.z] * weight.z
                  + skinning.skinPalette[joint.w] * weight.w;
    position = mul(skin, float4(position, 1.0)).xyz;
    normal = normalize(mul(skin, float4(normal, 0.0)).xyz);
    float3 axis = abs(normal.y) < 0.95 ? float3(0,1,0) : float3(1,0,0);
    tangent = float4(normalize(cross(axis, normal)), 1.0);
}
