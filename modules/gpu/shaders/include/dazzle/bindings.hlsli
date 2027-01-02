// What every shader for Dazzle can rely on. Textures and buffers come from ResourceDescriptorHeap[index], with the
// indices from Device::sampled() and Device::storage().
//
// Registers that the program fills:
//   b0      Pass::constants(), up to 128 bytes
//   b1, b2  Pass::uniforms()
// Graphics shaders also have draw_constant, from RenderPass::draw_constant() or the arguments of an indirect draw.
#ifndef DAZZLE_BINDINGS_HLSLI
#define DAZZLE_BINDINGS_HLSLI

cbuffer DrawConstant : register(b0, space1) {
  uint draw_constant;
};

SamplerState nearest_repeat : register(s0, space1);
SamplerState nearest_clamp : register(s1, space1);
SamplerState linear_repeat : register(s2, space1);
SamplerState linear_clamp : register(s3, space1);
SamplerState anisotropic_repeat : register(s4, space1);
SamplerState anisotropic_clamp : register(s5, space1);
// For shadow maps: 1 where the reference is nearer than the map. The first expects reversed depth.
SamplerComparisonState shadow_reversed : register(s6, space1);
SamplerComparisonState shadow_forward : register(s7, space1);

// An index into ResourceDescriptorHeap that stands for nothing, no_index in C++. There is an empty view at it, because a
// card may fetch a view before the branch that keeps a shader from using it.
static const uint no_index = 262143;
// What stands for nothing among numbers of anything else, no_place in C++.
static const uint no_place = 0xffffffff;

float3 to_srgb(float3 color)
{
  color = saturate(color);
  return select(color <= 0.0031308, color * 12.92, 1.055 * pow(color, 1.0 / 2.4) - 0.055);
}

float3 from_srgb(float3 color)
{
  return select(color <= 0.04045, color / 12.92, pow((color + 0.055) / 1.055, 2.4));
}

#endif
