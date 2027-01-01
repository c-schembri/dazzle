#include <dazzle/bindings.hlsli>

struct Constants {
  uint source;
  uint motion;
  uint depth;
  uint target;
  float2 size;
};

ConstantBuffer<Constants> constants : register(b0);

// Shows red as blue, so that a test can tell who was at work.
[numthreads(8, 8, 1)]
void SwapCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  Texture2D<float2> motion = ResourceDescriptorHeap[constants.motion];
  Texture2D<float> depth = ResourceDescriptorHeap[constants.depth];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 uv = (id.xy + 0.5) / constants.size;
  float3 light = source.SampleLevel(linear_clamp, uv, 0).bgr;
  // Green tells how things moved, where there is anything.
  light.g = depth.SampleLevel(nearest_clamp, uv, 0) > 0 ? abs(motion.SampleLevel(nearest_clamp, uv, 0).x) * 20 : 0;
  target[id.xy] = float4(light, 1);
}
