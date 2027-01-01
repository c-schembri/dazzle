#include "scene.hlsli"

struct Constants {
  uint count;
  uint arguments;
  uint counts;
  // Of this view, and of the two-sided instances within it.
  uint first_argument;
  uint first_two_sided;
  uint view;
};

ConstantBuffer<Constants> constants : register(b0);

struct CullView {
  float4 planes[6];
  // Pixels that one metre covers at a distance of one metre, over the error in pixels that is fine.
  float level_scale;
};

ConstantBuffer<CullView> view : register(b2);

struct DrawArguments {
  uint instance;
  uint index_count;
  uint instance_count;
  uint first_index;
  int vertex_offset;
  uint first_instance;
};

[numthreads(64, 1, 1)]
void CullCS(uint id : SV_DispatchThreadID)
{
  if (id >= constants.count) {
    return;
  }
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Instance instance = instances[id];
  Mesh mesh = meshes[instance.mesh];
  float3x3 turn = (float3x3)instance.transform;
  float3 center = mul(instance.transform, float4(mesh.center, 1));
  float3x3 columns = transpose(turn);
  float scale = sqrt(max(dot(columns[0], columns[0]), max(dot(columns[1], columns[1]), dot(columns[2], columns[2]))));
  float radius = mesh.radius * scale;
  for (uint i = 0; i < 6; ++i) {
    if (dot(view.planes[i], float4(center, 1)) < -radius) {
      return;
    }
  }

  float distance = max(length(center - frame.camera) - radius, 1e-3);
  uint level = 0;
  while (level + 1 < mesh.level_count && mesh.error[level + 1] * scale * view.level_scale <= distance) {
    ++level;
  }

  uint bucket = materials[instance.material].flags & (cutout | two_sided) ? 1 : 0;
  RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[constants.counts];
  RWStructuredBuffer<DrawArguments> arguments = ResourceDescriptorHeap[constants.arguments];
  uint place;
  InterlockedAdd(counts[constants.view * 2 + bucket], 1, place);
  DrawArguments draw;
  draw.instance = id;
  draw.index_count = mesh.index_count[level];
  draw.instance_count = 1;
  draw.first_index = mesh.first_index[level];
  draw.vertex_offset = 0;
  draw.first_instance = 0;
  arguments[constants.first_argument + (bucket ? constants.first_two_sided : 0) + place] = draw;
}
