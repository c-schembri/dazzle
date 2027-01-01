#include <dazzle/render/scene.hlsli>

struct Constants {
  uint target;
  uint count;
  uint amount;
  uint model;
};

ConstantBuffer<Constants> constants : register(b0);

// Place things along a line, and say that there are only some of them.
[numthreads(64, 1, 1)]
void PlaceCS(uint id : SV_DispatchThreadID)
{
  RWStructuredBuffer<dazzle::SetInstance> target = ResourceDescriptorHeap[constants.target];
  RWStructuredBuffer<uint> count = ResourceDescriptorHeap[constants.count];
  dazzle::SetInstance thing;
  thing.transform = float3x4(1, 0, 0, id * 4.0 - 6, 0, 1, 0, 0, 0, 0, 1, 0);
  thing.values = 0;
  thing.model = constants.model;
  target[id] = thing;
  if (!id) {
    count[1] = constants.amount;
  }
}
