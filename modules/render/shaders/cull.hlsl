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
  // 0 looks only at the planes. 1 leaves out what was hidden in the last picture, and notes it. 2 looks at what was
  // noted again, now that this picture has some depth.
  uint mode;
  uint pyramid;
  uint hidden;
  // The camera that the pyramid belongs to.
  float4x4 pyramid_view;
  float2 pyramid_projection;
  float2 pyramid_size;
  float pyramid_near;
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

// Whether a ball lies behind everything in the pyramid.
bool behind(float3 center, float radius)
{
  float3 c = mul(view.pyramid_view, float4(center, 1)).xyz;
  c.z = -c.z;
  if (c.z - radius <= view.pyramid_near) {
    return false;
  }
  // The exact bounds of a ball in perspective, by Michael Mara and Morgan McGuire.
  float2 cz = c.xy * c.z;
  float square = c.z * c.z - radius * radius;
  float2 root = radius * sqrt(c.xy * c.xy + square);
  float2 low = (cz - root) / square * view.pyramid_projection;
  float2 high = (cz + root) / square * view.pyramid_projection;
  float2 from = float2(low.x, -high.y) * 0.5 + 0.5;
  float2 to = float2(high.x, -low.y) * 0.5 + 0.5;
  // Antialiasing shifts each picture by up to half a pixel.
  float2 margin = 1 / view.pyramid_size;
  from = saturate(from - margin);
  to = saturate(to + margin);
  float2 size = (to - from) * view.pyramid_size;
  float level = ceil(log2(max(max(size.x, size.y), 1)));
  Texture2D<float> pyramid = ResourceDescriptorHeap[view.pyramid];
  float farthest = pyramid.SampleLevel(nearest_clamp, from, level);
  farthest = min(farthest, pyramid.SampleLevel(nearest_clamp, float2(to.x, from.y), level));
  farthest = min(farthest, pyramid.SampleLevel(nearest_clamp, float2(from.x, to.y), level));
  farthest = min(farthest, pyramid.SampleLevel(nearest_clamp, to, level));
  return view.pyramid_near / (c.z - radius) < farthest;
}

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
  float3 center = mul(instance.transform, float4(instance.center, 1));
  float3x3 columns = transpose(turn);
  float scale = sqrt(max(dot(columns[0], columns[0]), max(dot(columns[1], columns[1]), dot(columns[2], columns[2]))));
  float radius = instance.radius * scale;
  if (view.mode == 2) {
    StructuredBuffer<uint> noted = ResourceDescriptorHeap[view.hidden];
    if (!noted[id]) {
      return;
    }
  }
  if (view.mode == 1) {
    RWStructuredBuffer<uint> hidden = ResourceDescriptorHeap[view.hidden];
    hidden[id] = 0;
  }
  for (uint i = 0; i < 6; ++i) {
    if (dot(view.planes[i], float4(center, 1)) < -radius) {
      return;
    }
  }

  if (view.mode == 1 && view.pyramid != no_index) {
    if (behind(mul(instance.last_transform, float4(instance.center, 1)), radius)) {
      RWStructuredBuffer<uint> hidden = ResourceDescriptorHeap[view.hidden];
      hidden[id] = 1;
      return;
    }
  }
  if (view.mode == 2 && behind(center, radius)) {
    return;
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
