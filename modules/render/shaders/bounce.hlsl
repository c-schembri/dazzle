#include <dazzle/render/rays.hlsli>

using namespace dazzle;

struct Constants {
  uint source;
  uint target;
  // The normal and the distance along the view of each place, now and in the last picture.
  uint guide;
  uint last_guide;
  uint history;
  float2 size;
  uint step;
  // The short averages.
  uint recent;
  uint last_recent;
};

ConstantBuffer<Constants> constants : register(b0);

// The middle of the pixel in the depth that a texel of these smaller pictures stands for.
float2 place_of(uint2 id)
{
  return (floor((id + 0.5) / constants.size * frame.size) + 0.5) / frame.size;
}

float3 world_position(float2 uv, float distance)
{
  return view_to_world(float3((uv * float2(2, -2) + float2(-1, 1) - frame.jitter) / frame.projection, -1) * distance);
}

// Light from one random direction, and the guide for everything after.
[numthreads(8, 8, 1)]
void BounceCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  RWTexture2D<float4> guide = ResourceDescriptorHeap[constants.guide];
  float2 uv = place_of(id.xy);
  if (depths.SampleLevel(nearest_clamp, uv, 0) == 0) {
    target[id.xy] = 0;
    guide[id.xy] = 0;
    return;
  }
  float3 center = view_position(depths, uv);
  float3 normal = mul(transpose((float3x3)frame.view), view_normal(depths, uv, center));
  float3 position = view_to_world(center);
  guide[id.xy] = float4(normal, -center.z);

  uint seed = scramble(id.x + scramble(id.y + scramble(frame.step)));
  float3 direction = scatter(normal, seed);
  float3 light = trace_scene(position + normal * (0.002 * -center.z + 0.005), direction, false, seed).rgb;
  // Rare bright hits would flicker.
  float brightest = max(light.r, max(light.g, light.b));
  target[id.xy] = float4(light * min(1, 20 / max(brightest, 1e-4)), 1);
}

// Averages over time. Alpha counts how many pictures are in it. A shorter average beside it follows changes faster.
[numthreads(8, 8, 1)]
void GatherCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  Texture2D<float4> guides = ResourceDescriptorHeap[constants.guide];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  RWTexture2D<float4> recent = ResourceDescriptorHeap[constants.recent];
  float4 now = source.Load(int3(id.xy, 0));
  float4 guide = guides.Load(int3(id.xy, 0));
  target[id.xy] = now;
  recent[id.xy] = now;
  if (guide.w <= 0 || constants.history == no_index) {
    return;
  }
  Texture2D<float4> history = ResourceDescriptorHeap[constants.history];
  Texture2D<float4> last_recent = ResourceDescriptorHeap[constants.last_recent];
  Texture2D<float4> last_guides = ResourceDescriptorHeap[constants.last_guide];
  float3 last = to_last(world_position(place_of(id.xy), guide.w));
  float2 place = last.xy * constants.size - 0.5;
  int2 corner = int2(floor(place));
  float2 part = place - corner;
  float4 past = 0;
  float3 quick = 0;
  float weights = 0;
  for (uint i = 0; i < 4; ++i) {
    int2 step = int2(i & 1, i >> 1);
    int2 texel = corner + step;
    if (any(texel < 0) || any(texel >= int2(constants.size))) {
      continue;
    }
    float4 before = last_guides.Load(int3(texel, 0));
    if (abs(before.w - last.z) < 0.05 * last.z && dot(before.xyz, guide.xyz) > 0.8) {
      float2 both = lerp(1 - part, part, step);
      float weight = both.x * both.y;
      past += history.Load(int3(texel, 0)) * weight;
      quick += last_recent.Load(int3(texel, 0)).rgb * weight;
      weights += weight;
    }
  }
  if (weights < 0.1) {
    return;
  }
  past /= weights;
  quick /= weights;
  // When the light changes, the long average must not stray far from what the short one says around here.
  float3 mean = 0;
  float3 square = 0;
  float samples = 0;
  int2 middle = int2(round(place));
  for (int y = -3; y <= 3; ++y) {
    for (int x = -3; x <= 3; ++x) {
      int2 texel = middle + int2(x, y);
      if (all(texel >= 0) && all(texel < int2(constants.size))) {
        float3 light = last_recent.Load(int3(texel, 0)).rgb;
        mean += light;
        square += light * light;
        ++samples;
      }
    }
  }
  mean /= max(samples, 1);
  float3 spread = sqrt(max(square / max(samples, 1) - mean * mean, 0)) * 1.5 + 0.02 * mean;
  float count = min(past.a + 1, 32);
  past.rgb = clamp(past.rgb, mean - spread, mean + spread);
  target[id.xy] = float4(lerp(past.rgb, now.rgb, 1 / count), count);
  recent[id.xy] = float4(lerp(quick, now.rgb, 1 / min(count, 8)), 1);
}

// Averages over the same surface nearby. Each round looks twice as far.
[numthreads(8, 8, 1)]
void SpreadCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  Texture2D<float4> guides = ResourceDescriptorHeap[constants.guide];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float4 guide = guides.Load(int3(id.xy, 0));
  if (guide.w <= 0) {
    target[id.xy] = 0;
    return;
  }
  float3 position = world_position(place_of(id.xy), guide.w);
  float3 sum = 0;
  float weights = 0;
  for (int y = -2; y <= 2; ++y) {
    for (int x = -2; x <= 2; ++x) {
      int2 texel = int2(id.xy) + int2(x, y) * int(constants.step);
      if (any(texel < 0) || any(texel >= int2(constants.size))) {
        continue;
      }
      float4 other = guides.Load(int3(texel, 0));
      if (other.w <= 0) {
        continue;
      }
      float3 apart = world_position(place_of(texel), other.w) - position;
      float weight = exp(-0.5 * (x * x + y * y)) * pow(saturate(dot(other.xyz, guide.xyz)), 16);
      weight *= saturate(1 - abs(dot(apart, guide.xyz)) / (0.01 * guide.w));
      sum += source.Load(int3(texel, 0)).rgb * weight;
      weights += weight;
    }
  }
  target[id.xy] = float4(sum / max(weights, 1e-4), 1);
}
