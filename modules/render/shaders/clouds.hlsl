#include "scene.hlsli"

struct Constants {
  uint target;
  uint noise;
  uint history;
  uint steps;
  float2 size;
  float bottom;
  float top;
  float3 offset;
  float cover;
  float density;
  float scale;
  // The middle and half the side of the square that shadows are drawn for.
  float2 center;
  float reach;
};

ConstantBuffer<Constants> constants : register(b0);

static const uint noise_size = 64;

float3 random_place(int3 cell, int period)
{
  uint3 c = uint3((cell % period + period) % period);
  uint3 v = c * 1664525 + 1013904223;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  v ^= v >> 16;
  v.x += v.y * v.z;
  v.y += v.z * v.x;
  v.z += v.x * v.y;
  return (v >> 8) / 16777216.0;
}

// How near the closest of many scattered points is. Repeats after a whole number of cells.
float puffs(float3 place, int period)
{
  place *= period;
  int3 cell = int3(floor(place));
  float nearest = 1;
  for (int i = 0; i < 27; ++i) {
    int3 next = cell + int3(i % 3, i / 3 % 3, i / 9) - 1;
    float3 apart = next + random_place(next, period) - place;
    nearest = min(nearest, dot(apart, apart));
  }
  return 1 - sqrt(nearest);
}

float waves(float3 place, int period)
{
  place *= period;
  int3 cell = int3(floor(place));
  float3 part = place - cell;
  float3 smooth_part = part * part * (3 - 2 * part);
  float sum = 0;
  for (int i = 0; i < 8; ++i) {
    int3 corner = int3(i & 1, i >> 1 & 1, i >> 2);
    float3 weight = lerp(1 - smooth_part, smooth_part, corner);
    sum += weight.x * weight.y * weight.z * dot(random_place(cell + corner, period) * 2 - 1, part - corner);
  }
  return sum * 0.5 + 0.5;
}

// Large shapes, and small ones that wear down their edges.
[numthreads(4, 4, 4)]
void CloudNoiseCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture3D<float2> target = ResourceDescriptorHeap[constants.target];
  float3 place = (id + 0.5) / noise_size;
  float wave = waves(place, 4) * 0.6 + waves(place, 8) * 0.3 + waves(place, 16) * 0.1;
  float puff = puffs(place, 4) * 0.6 + puffs(place, 8) * 0.3 + puffs(place, 16) * 0.1;
  float fine = puffs(place, 8) * 0.6 + puffs(place, 16) * 0.4;
  target[id] = float2(saturate(wave * 0.5 + puff * 0.7), fine);
}

// Light lost for each metre at a place.
float thickness(float3 place, bool fine)
{
  float height = (place.y - constants.bottom) / (constants.top - constants.bottom);
  if (height <= 0 || height >= 1) {
    return 0;
  }
  Texture3D<float2> noise = ResourceDescriptorHeap[constants.noise];
  float3 at = (place - constants.offset) / constants.scale;
  // Flat below and round above. Two sizes that do not match hide that the shapes repeat.
  float profile = smoothstep(0, 0.1, height) * smoothstep(1, 0.4, height);
  float shape = noise.SampleLevel(linear_repeat, at, 0).x * 0.75 + noise.SampleLevel(linear_repeat, at * 0.37, 0).x * 0.25;
  // The noise keeps to the middle of its range. Spread it, so that the cover is about what was asked for.
  float amount = saturate((shape - 0.3) / 0.5) * profile - (1 - constants.cover);
  if (amount <= 0) {
    return 0;
  }
  if (fine) {
    amount -= (1 - noise.SampleLevel(linear_repeat, at * 6.3, 0).y) * 0.3 * saturate(1 - amount * 2);
  }
  return saturate(amount * 6) * constants.density;
}

// Most light goes on ahead, and a little comes back.
float scattering(float facing, float ahead)
{
  float square = ahead * ahead;
  return (1 - square) / (4 * pi * pow(1 + square - 2 * ahead * facing, 1.5));
}

// The light that clouds send on, and in alpha the part of the sky behind them that is left.
[numthreads(8, 8, 1)]
void CloudsCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 uv = (id.xy + 0.5) / constants.size;
  float2 place = uv * float2(2, -2) + float2(-1, 1);
  float3 direction = normalize(mul(transpose((float3x3)frame.view), float3(place / frame.projection, -1)));
  const float farthest = 40000;
  float2 ends = (float2(constants.bottom, constants.top) - frame.camera.y) / (abs(direction.y) < 1e-5 ? 1e-5 : direction.y);
  float start = max(min(ends.x, ends.y), 0);
  float end = min(max(ends.x, ends.y), farthest);
  float3 light = 0;
  float left = 1;
  if (start < end) {
    float stride = min(end - start, 12000) / constants.steps;
    float shift = frac(52.9829189 * frac(dot(id.xy + 5.588238 * (frame.step % 16), float2(0.06711056, 0.00583715))));
    float facing = dot(direction, frame.sun_direction);
    float3 below = sky_light(float3(0, -1, 0));
    float3 above = sky_light(float3(0, 1, 0));
    float mean_distance = 0;
    float weights = 0;
    for (uint i = 0; i < constants.steps && left > 0.01; ++i) {
      float distance = start + (i + shift) * stride;
      float3 at = frame.camera + direction * distance;
      float loss = thickness(at, true);
      if (loss <= 0) {
        continue;
      }
      // How much is in the way of the sun, in steps that grow.
      float depth = 0;
      float reach = (constants.top - constants.bottom) * 0.04;
      float walked = 0;
      for (uint j = 0; j < 5; ++j) {
        depth += thickness(at + frame.sun_direction * (walked + reach * 0.5), false) * reach;
        walked += reach;
        reach *= 1.8;
      }
      // Light that bounces more often gets deeper and loses its direction.
      float sun = 0;
      float part = 2.5;
      float loss_left = 1;
      for (uint k = 0; k < 4; ++k) {
        float ahead = 0.7 * loss_left;
        sun += part * exp(-depth * loss_left) * lerp(scattering(facing, ahead), scattering(facing, -0.3 * ahead), 0.3);
        part *= 0.7;
        loss_left *= 0.35;
      }
      float height = saturate((at.y - constants.bottom) / (constants.top - constants.bottom));
      float3 here = frame.sun_color * sun + lerp(below, above, 0.3 + 0.7 * height) * 0.6;
      float passes = exp(-loss * stride);
      light += left * (1 - passes) * here;
      mean_distance += left * (1 - passes) * distance;
      weights += left * (1 - passes);
      left *= passes;
    }
    // The air in between takes them away towards the horizon.
    float clear = exp(-mean_distance / max(weights, 1e-4) / (farthest * 0.4));
    light *= clear;
    left = lerp(1, left, clear);
  }
  float4 now = float4(light, left);
  if (constants.history != no_index) {
    // Only turning the camera moves what is this far away.
    float4 last = mul(frame.last_view_projection, float4(direction, 0));
    float2 old = last.xy / last.w * float2(0.5, -0.5) + 0.5;
    if (last.w > 0 && all(old > 0) && all(old < 1)) {
      Texture2D<float4> history = ResourceDescriptorHeap[constants.history];
      now = lerp(history.SampleLevel(linear_clamp, old, 0), now, 0.1);
    }
  }
  target[id.xy] = now;
}

// The part of the sun that gets through the whole layer, for places on its lower side.
[numthreads(8, 8, 1)]
void CloudShadowCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture2D<float> target = ResourceDescriptorHeap[constants.target];
  float2 across = constants.center + ((id.xy + 0.5) / constants.size * 2 - 1) * constants.reach;
  float3 stride = float3(frame.sun_direction.x, 0, frame.sun_direction.z) / max(frame.sun_direction.y, 0.05);
  stride = (stride + float3(0, 1, 0)) * (constants.top - constants.bottom) / constants.steps;
  float depth = 0;
  for (uint i = 0; i < constants.steps; ++i) {
    depth += thickness(float3(across.x, constants.bottom, across.y) + stride * (i + 0.5), false) * length(stride);
  }
  target[id.xy] = exp(-depth);
}
