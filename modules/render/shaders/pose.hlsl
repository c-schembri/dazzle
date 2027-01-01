#include <dazzle/render/pose.hlsli>

using namespace dazzle;

struct Constants {
  uint target;
  uint instance;
  uint count;
};

ConstantBuffer<Constants> constants : register(b0);

// Write out the vertices of an instance, so that rays can hit them where they are now.
[numthreads(64, 1, 1)]
void PoseCS(uint3 id : SV_DispatchThreadID)
{
  if (id.x >= constants.count) {
    return;
  }
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  RWStructuredBuffer<PosedVertex> target = ResourceDescriptorHeap[constants.target];
  Instance instance = instances[constants.instance];
  float3 last_position;
  Vertex vertex = posed_vertex(instance, meshes[instance.mesh], id.x, last_position);
  PosedVertex output = {vertex.position, vertex.normal};
  target[id.x] = output;
}
