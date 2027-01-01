#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  uint source;
  uint target;
  uint2 source_size;
  uint2 size;
};

ConstantBuffer<Constants> constants : register(b0);

// The farthest depth of every source texel that touches this one.
[numthreads(8, 8, 1)]
void PyramidCS(uint3 id : SV_DispatchThreadID)
{
  if (any(id.xy >= constants.size)) {
    return;
  }
  Texture2D<float> source = ResourceDescriptorHeap[constants.source];
  RWTexture2D<float> target = ResourceDescriptorHeap[constants.target];
  uint2 from = id.xy * constants.source_size / constants.size;
  uint2 to = ((id.xy + 1) * constants.source_size + constants.size - 1) / constants.size;
  float farthest = 1;
  for (uint y = from.y; y < to.y; ++y) {
    for (uint x = from.x; x < to.x; ++x) {
      farthest = min(farthest, source.Load(int3(x, y, 0)));
    }
  }
  target[id.xy] = farthest;
}
