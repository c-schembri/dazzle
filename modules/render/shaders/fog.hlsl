// Haze that knows shadows and lamps: a block of cells in front of the camera, each with the light that reaches it.
#include <dazzle/render/lighting.hlsli>

using namespace dazzle;

struct Constants {
  // Where the camera of the last picture was, and its cells, or no_index.
  float3 last_camera;
  uint history;
  uint source;
  uint target;
};

ConstantBuffer<Constants> constants : register(b0);

// Where a cell ends, as a distance from the camera. It begins where the one before it ends.
float cell_end(int cell)
{
  return cell < 0 ? 0 : fog_distance((cell + 0.5) / fog_grid.z);
}

float3 direction_of(float2 place)
{
  float2 corner = place / fog_grid.xy * float2(2, -2) + float2(-1, 1);
  return normalize(mul(transpose((float3x3)frame.view), float3(corner / frame.projection, -1)));
}

// Light of all lamps that the haze at a place sends on.
float3 lamps_at(float3 world, float2 place, float depth, float size)
{
  SurfacePoint at = (SurfacePoint)0;
  at.pixel = place / fog_grid.xy * frame.size;
  at.depth = depth;
  uint first = cluster_of(at);
  StructuredBuffer<uint> clusters = ResourceDescriptorHeap[frame.clusters];
  StructuredBuffer<Light> lights = ResourceDescriptorHeap[frame.lights];
  float3 sum = 0;
  for (uint word = 0; word * 32 < frame.light_count; ++word) {
    uint bits = clusters[first + word];
    while (bits) {
      Light source = lights[word * 32 + firstbitlow(bits)];
      bits &= bits - 1;
      float3 apart = source.position - world;
      float3 direction;
      // A lamp within a cell lights all of it, and not only the one place that is looked at.
      float strength = lamp_strength(source, apart, 0.25 * size * size + 0.01, direction);
      if (strength > 0 && source.shadow != no_index) {
        strength *= light_visibility(source, world, 0, apart, length(apart));
      }
      sum += source.color * strength;
    }
  }
  return sum * frame.fog_lamps;
}

[numthreads(4, 4, 4)]
void FogLightCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture3D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 middle = id.xy + 0.5;
  float2 place = middle;
  float part = 0.5;
  if (constants.history != no_index) {
    // Another place in each picture. Together they know all of the cell.
    float turn = frame.step % 32;
    place += frac(float2(0.7548777, 0.5698403) * turn + 0.5) - 0.5;
    part = frac(0.618034 * turn + 52.9829189 * frac(dot(id.xy, float2(0.06711056, 0.00583715))));
  }
  float begin = cell_end(int(id.z) - 1);
  float end = cell_end(id.z);
  float distance = lerp(begin, end, part);
  float3 direction = direction_of(place);
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  float surface = frame.near_distance / max(depths.SampleLevel(nearest_clamp, place / fog_grid.xy, 0), 1e-7);
  surface /= dot(direction, -frame.view[2].xyz);
  if (begin < surface + end - begin) {
    // This cell or the next one reaches behind a surface. The light there must not shine through to this side.
    distance = min(distance, surface * 0.99);
  }
  float3 world = frame.camera + direction * distance;
  float depth = distance * dot(direction, -frame.view[2].xyz);
  float3 light = haze_around(direction) + sun_in_haze(direction) * sun_visibility(world, 0, depth);
  if (frame.light_count && frame.fog_lamps > 0) {
    light += lamps_at(world, clamp(place, 0, fog_grid.xy - 0.01), depth, end - begin);
  }
  if (constants.history != no_index) {
    Texture3D<float4> history = ResourceDescriptorHeap[constants.history];
    float3 steady = frame.camera + direction_of(middle) * lerp(begin, end, 0.5);
    float4 last = mul(frame.last_view_projection, float4(steady, 1));
    float2 uv = last.xy / max(last.w, 1e-4) * float2(0.5, -0.5) + 0.5;
    // Only as far from this very cell as the camera moved. Any error here would add up and carry light along.
    float moved = fog_part(length(steady - constants.last_camera)) - fog_part(length(steady - frame.camera));
    float deep = (id.z + 0.5) / fog_grid.z + moved;
    if (last.w > 0 && all(uv > 0) && all(uv < 1) && deep < 1) {
      light = lerp(history.SampleLevel(linear_clamp, float3(uv, deep), 0).rgb, light, 0.07);
    }
  }
  target[id] = float4(light, 1);
}

// The mean light of all haze between the camera and the end of each cell, where haze in front of other haze hides it.
[numthreads(8, 8, 1)]
void FogSumCS(uint3 id : SV_DispatchThreadID)
{
  Texture3D<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture3D<float4> target = ResourceDescriptorHeap[constants.target];
  float3 direction = direction_of(id.xy + 0.5);
  float3 sum = 0;
  float weights = 0;
  float left = 1;
  for (uint i = 0; i < fog_grid.z; ++i) {
    float next = left_by_fog(direction, cell_end(i));
    // In air so clear that this is nothing, all cells count alike.
    float weight = left - next + 1e-7;
    sum += source.Load(int4(id.xy, i, 0)).rgb * weight;
    weights += weight;
    left = next;
    target[uint3(id.xy, i)] = float4(sum / weights, 1);
  }
}
