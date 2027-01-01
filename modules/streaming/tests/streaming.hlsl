#include <dazzle/bindings.hlsli>

struct Constants {
  uint source;
  uint target;
  uint width;
};

ConstantBuffer<Constants> constants : register(b0);

// Copy the finest level that the texture shows, and then how many levels those are.
[numthreads(8, 8, 1)]
void LookCS(uint2 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  uint3 size;
  source.GetDimensions(0, size.x, size.y, size.z);
  if (all(id < size.xy) && id.x < constants.width) {
    uint4 color = uint4(source.Load(int3(id, 0)) * 255 + 0.5);
    target[1 + id.y * constants.width + id.x] = color.r | color.g << 8 | color.b << 16 | color.a << 24;
  }
  if (all(id == 0)) {
    target[0] = size.x;
  }
}
