#pragma once

// Included after shader_io.h in Slang and inside namespace shaderio on the host.
// Only the tile GBuffer MDI buffer uses this stride. Keep shadow, forward,
// depth and the direct-draw UBO on the regular DrawUniforms layout.
struct GBufferDraw
{
  mat4 modelMatrix;
  vec4 baseColorFactor;
  float metallicFactor;
  float roughnessFactor;
  float normalScale;
  float alphaCutoff;
  uint32_t materialSlots;
  uint32_t extraDraw;
  int32_t occlusionTextureIndex;
  float occlusionStrength;
  vec3 emissiveFactor;
  int32_t emissiveTextureIndex;
  mat4 prevModelMatrix;
};
