#include <dazzle/bindings.hlsli>

struct Constants {
  uint target;
};

ConstantBuffer<Constants> constants : register(b0);

[numthreads(1, 1, 1)]
void DoubleCS()
{
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  target[0] = 42;
}
