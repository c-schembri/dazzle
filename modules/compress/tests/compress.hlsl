#include <dazzle/bindings.hlsli>

struct Constants {
  uint source;
  uint target;
  uint level;
  uint width;
};

ConstantBuffer<Constants> constants : register(b0);

[numthreads(1, 1, 1)]
void ReadCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<float4> target = ResourceDescriptorHeap[constants.target];
  target[id.x + id.y * constants.width] = source.Load(int3(id.xy, constants.level));
}
