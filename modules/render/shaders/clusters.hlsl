#include "scene.hlsli"

struct Constants {
  uint clusters;
};

ConstantBuffer<Constants> constants : register(b0);

// One bit for each light that may reach a block of the view.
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
  uint first = ((id.z * cluster_grid.y + id.y) * cluster_grid.x + id.x) * light_words;
  for (uint word = 0; word < light_words; ++word) {
    uint bits = 0;
    for (uint i = word * 32; i < min(frame.light_count, word * 32 + 32); ++i) {
      float3 center = mul(frame.view, float4(lights[i].position, 1)).xyz;
      float3 apart = center - clamp(center, box_low, box_high);
      if (dot(apart, apart) <= lights[i].range * lights[i].range) {
        bits |= 1u << (i & 31);
      }
    }
    clusters[first + word] = bits;
  }
}
