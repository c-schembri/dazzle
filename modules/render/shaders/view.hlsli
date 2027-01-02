#pragma once
// What one view can see.
#include <dazzle/render/scene.hlsli>

using namespace dazzle;

static const uint plane_limit = 12;

struct CullView {
  float4 planes[plane_limit];
  // Pixels that one metre covers at a distance of one metre, over the error in pixels that is fine.
  float level_scale;
  // 0 looks only at the planes. 1 leaves out what was hidden in the last picture, and notes it. 2 looks at what was
  // noted again, now that this picture has some depth.
  uint mode;
  uint pyramid;
  uint hidden;
  // The camera that the pyramid belongs to.
  float4x4 pyramid_view;
  // Where this view looks from, or with w = 0 the way towards its light.
  float4 eye;
  float2 pyramid_projection;
  float2 pyramid_size;
  float pyramid_near;
  // What is nearer to the camera than this casts shadows with the detail that it has here, because the texels of this
  // view cannot show more.
  float coarse;
  // Leaves out instances that move.
  uint resting;
  // Whether the pyramid shows anything yet. The two indices above are valid even then: an RX 9070 XT was lost when they
  // were not, although a branch kept the shader from using them.
  uint has_pyramid;
};

ConstantBuffer<CullView> view : register(b2);

struct DrawArguments {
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

float largest_scale(float3x4 transform)
{
  float3x3 columns = transpose((float3x3)transform);
  return sqrt(max(dot(columns[0], columns[0]), max(dot(columns[1], columns[1]), dot(columns[2], columns[2]))));
}

bool outside(float3 center, float radius)
{
  for (uint i = 0; i < plane_limit; ++i) {
    if (dot(view.planes[i], float4(center, 1)) < -radius) {
      return true;
    }
  }
  return false;
}
