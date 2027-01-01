#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  uint clusters;
};

ConstantBuffer<Constants> constants : register(b0);

// Whether a ball touches a box, both as the camera sees them.
bool touches(float3 position, float radius, float3 box_low, float3 box_high)
{
  float3 center = mul(frame.view, float4(position, 1)).xyz;
  float3 apart = center - clamp(center, box_low, box_high);
  return dot(apart, apart) <= radius * radius;
}

// One bit for each light and decal that may reach a block of the view.
[numthreads(4, 3, 4)]
void ClustersCS(uint3 id : SV_DispatchThreadID)
{
  RWStructuredBuffer<uint> clusters = ResourceDescriptorHeap[constants.clusters];
  StructuredBuffer<Light> lights = ResourceDescriptorHeap[frame.lights];
  float near = cluster_edge(id.z);
  float far = cluster_edge(id.z + 1);
  float2 low = float2(id.xy) / cluster_grid.xy * 2 - 1;
  float2 high = float2(id.xy + 1) / cluster_grid.xy * 2 - 1;
  // Clusters count from the top of the picture.
  float2 from = float2(low.x, -high.y) / frame.projection;
  float2 to = float2(high.x, -low.y) / frame.projection;
  float3 box_low = float3(min(from * near, from * far), -far);
  float3 box_high = float3(max(to * near, to * far), -near);
  uint first = ((id.z * cluster_grid.y + id.y) * cluster_grid.x + id.x) * cluster_words;
  for (uint word = 0; word < light_words; ++word) {
    uint bits = 0;
    for (uint i = word * 32; i < min(frame.light_count, word * 32 + 32); ++i) {
      if (touches(lights[i].position, lights[i].range, box_low, box_high)) {
        bits |= 1u << (i & 31);
      }
    }
    clusters[first + word] = bits;
  }
  StructuredBuffer<Decal> decals = ResourceDescriptorHeap[frame.decals];
  for (uint part = 0; part < decal_words; ++part) {
    uint bits = 0;
    for (uint i = part * 32; i < min(frame.decal_count, part * 32 + 32); ++i) {
      if (touches(decals[i].center, decals[i].radius, box_low, box_high)) {
        bits |= 1u << (i & 31);
      }
    }
    clusters[first + light_words + part] = bits;
  }
}
