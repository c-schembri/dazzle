// Turns what a light probe saw around it into light for surfaces.
#include <dazzle/render/lighting.hlsli>

using namespace dazzle;

struct Constants {
  // Six pictures beside each other, and the turn of the camera for each of them.
  uint light;
  uint depth;
  uint views;
  // Where the probe keeps its light and its distances.
  uint target;
  uint distances;
  // Keeps the next one within one register, as in C++.
  uint unused;
  uint2 tile;
  // Nothing farther away than this matters.
  float farthest;
  float near_distance;
  // For ProbeFollowCS: the part of the way that light goes in this picture, and what new probes gain.
  float amount;
  float gain;
};

ConstantBuffer<Constants> constants : register(b0);

static const uint sides = 6;
static const uint side = 16;
static const uint pixels = sides * side * side;

// What the probe saw, read once for all threads: waiting for a texture in each of them took most of the time. First the
// light, and then the distance, which is negative for the back of something solid.
groupshared float4 seen[pixels];

// The direction of a pixel before the camera turned, and the part of the surroundings that it covers.
float3 before_turn(uint2 pixel, out float covers)
{
  float2 place = (pixel + 0.5) / side * float2(2, -2) + float2(-1, 1);
  float far = length(float3(place, 1));
  // Pixels in the corners cover less.
  covers = 1 / (far * far * far);
  return float3(place, -1) / far;
}

float3x3 turn_of(uint face)
{
  StructuredBuffer<float4x4> views = ResourceDescriptorHeap[constants.views];
  return transpose((float3x3)views[face]);
}

void read_pixels(uint thread, bool with_light)
{
  Texture2D<float4> lights = ResourceDescriptorHeap[constants.light];
  Texture2D<float> depths = ResourceDescriptorHeap[constants.depth];
  for (uint i = thread; i < pixels; i += 64) {
    uint face = i / (side * side);
    uint2 pixel = uint2(i % side, i / side % side);
    int3 place = int3(pixel.x + face * side, pixel.y, 0);
    float depth = depths.Load(place);
    float4 light = lights.Load(place);
    float covers;
    float3 way = before_turn(pixel, covers);
    float distance = constants.farthest;
    if (depth > 0) {
      distance = min(constants.near_distance / (depth * -way.z), constants.farthest);
      distance = light.a < 0.5 ? -distance : distance;
    } else if (with_light) {
      light.rgb = sky_color(mul(turn_of(face), way));
    }
    seen[i] = float4(light.rgb, distance);
  }
}

// The light that arrives on a surface at the probe, for each way that it may face.
[numthreads(8, 8, 1)]
void ProbeCS(uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex)
{
  read_pixels(thread, true);
  GroupMemoryBarrierWithGroupSync();
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float3 normal = tile_direction(id.xy, probe_light_side);
  float3 sum = 0;
  float weights = 0;
  for (uint face = 0; face < sides; ++face) {
    float3 turned = mul(normal, turn_of(face));
    for (uint i = 0; i < side * side; ++i) {
      float covers;
      float weight = saturate(dot(before_turn(uint2(i % side, i / side), covers), turned));
      weight *= covers;
      sum += seen[face * side * side + i].rgb * weight;
      weights += weight;
    }
  }
  target[constants.tile * probe_light_side + id.xy] = float4(sum / weights, 1);
}

// How far away things are in each direction, and the square of that. A probe within something solid sees nothing.
[numthreads(8, 8, 1)]
void ProbeDistanceCS(uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex)
{
  read_pixels(thread, false);
  GroupMemoryBarrierWithGroupSync();
  RWTexture2D<float2> target = ResourceDescriptorHeap[constants.distances];
  float3 way = tile_direction(id.xy, probe_distance_side);
  float2 sum = 0;
  float weights = 0;
  float backs = 0;
  float all = 0;
  for (uint face = 0; face < sides; ++face) {
    float3 turned = mul(way, turn_of(face));
    for (uint i = 0; i < side * side; ++i) {
      float covers;
      float weight = pow(saturate(dot(before_turn(uint2(i % side, i / side), covers), turned)), 50);
      weight *= covers;
      float distance = seen[face * side * side + i].w;
      backs += distance < 0 ? covers : 0;
      all += covers;
      distance = abs(distance);
      sum += float2(distance, distance * distance) * weight;
      weights += weight;
    }
  }
  target[constants.tile * probe_distance_side + id.xy] = backs > all / 4 ? float2(-1, 1) : sum / weights;
}

// Moves the light that shows towards what probes saw last, so that nothing jumps.
[numthreads(8, 8, 1)]
void ProbeFollowCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.light];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float4 wanted = source.Load(int3(id.xy, 0));
  if (wanted.a == 0) {
    return;
  }
  float4 now = target[id.xy];
  float3 light = now.a > 0 ? lerp(now.rgb, wanted.rgb, constants.amount) : wanted.rgb;
  target[id.xy] = float4(light, min(now.a + constants.gain, 1));
}
