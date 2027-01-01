#include <dazzle/bindings.hlsli>

struct Constants {
  uint source;
  uint target;
  uint2 size;
  uint depth;
  uint srgb;
  float alpha_scale;
};

ConstantBuffer<Constants> constants : register(b0);

float4 finish(float4 color)
{
  color.a = constants.alpha_scale == 1 ? color.a : saturate(color.a * constants.alpha_scale);
  if (constants.srgb) {
    color.rgb = to_srgb(color.rgb);
  }
  return color;
}

// One sample in the middle of each new texel averages the four below it.
[numthreads(8, 8, 1)]
void MipFlatCS(uint3 id : SV_DispatchThreadID)
{
  Texture2DArray<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2DArray<float4> target = ResourceDescriptorHeap[constants.target];
  if (any(id.xy >= constants.size)) {
    return;
  }
  float2 place = (id.xy + 0.5) / constants.size;
  target[id] = finish(source.SampleLevel(linear_clamp, float3(place, id.z), 0));
}

[numthreads(4, 4, 4)]
void MipVolumeCS(uint3 id : SV_DispatchThreadID)
{
  Texture3D<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture3D<float4> target = ResourceDescriptorHeap[constants.target];
  uint3 size = uint3(constants.size, constants.depth);
  if (any(id >= size)) {
    return;
  }
  target[id] = finish(source.SampleLevel(linear_clamp, (id + 0.5) / size, 0));
}
