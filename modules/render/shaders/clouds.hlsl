#include <dazzle/render/scene.hlsli>

using namespace dazzle;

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
  // For each texel the depth where its look ends, and how far away the clouds in it are. Now and in the last picture.
  uint guide;
  uint last_guide;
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

// Stands for the depth of the sky.
static const float sky_depth = 60000;
// Clouds farther away than this are lost in the air.
static const float farthest = 40000;

// Where a look enters and leaves the layer.
float2 layer_along(float3 direction)
{
  float up = abs(direction.y) < 1e-5 ? 1e-5 : direction.y;
  float2 ends = (float2(constants.bottom, constants.top) - frame.camera.y) / up;
  return float2(max(min(ends.x, ends.y), 0), min(max(ends.x, ends.y), farthest));
}

// What a look through clouds has gathered so far.
struct Gathered {
  float3 light;
  // The part of what is behind that still gets through.
  float left;
  float distances;
  float weights;
};

// Go through some metres of cloud around a place.
void gather(inout Gathered seen, float3 direction, float distance, float stride)
{
  float3 at = frame.camera + direction * distance;
  float loss = thickness(at, true);
  if (loss <= 0) {
    return;
  }
  float sun = 0;
  if (any(frame.sun_color > 0)) {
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
    float facing = dot(direction, frame.sun_direction);
    float part = 2.5;
    float loss_left = 1;
    for (uint k = 0; k < 4; ++k) {
      float ahead = 0.7 * loss_left;
      sun += part * exp(-depth * loss_left) * lerp(scattering(facing, ahead), scattering(facing, -0.3 * ahead), 0.3);
      part *= 0.7;
      loss_left *= 0.35;
    }
  }
  float height = saturate((at.y - constants.bottom) / (constants.top - constants.bottom));
  float3 around = lerp(sky_light(float3(0, -1, 0)), sky_light(float3(0, 1, 0)), 0.3 + 0.7 * height);
  float3 here = through_fog(frame.sun_color * sun + around * 0.6, direction, distance);
  float passes = exp(-loss * stride);
  float weight = seen.left * (1 - passes);
  seen.light += weight * here;
  seen.distances += weight * distance;
  seen.weights += weight;
  seen.left *= passes;
}

float mean_distance(Gathered seen)
{
  return seen.distances / max(seen.weights, 1e-4);
}

// The air in between gives clouds the colour of the sky towards the horizon. What is behind them stays hidden.
float4 finish(Gathered seen, float3 direction)
{
  float clear = exp(-mean_distance(seen) / (farthest * 0.4));
  float3 air = through_fog(sky_color(normalize(float3(direction.x, max(direction.y, 1e-3), direction.z))), direction, 1e5);
  return float4(seen.light * clear + air * ((1 - clear) * (1 - seen.left)), seen.left);
}

float3 look_direction(float2 place)
{
  return normalize(mul(transpose((float3x3)frame.view), float3(place / frame.projection, -1)));
}

// The depth of one of the pixels under a texel of the smaller picture: the nearest and the farthest in turns, so that
// both sides of every edge find a neighbour of their own.
float depth_under(uint2 id, float2 place)
{
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  float2 uv = (place + frame.jitter) * float2(0.5, -0.5) + 0.5;
  float2 apart = 0.25 / constants.size;
  float4 found = float4(
    depths.SampleLevel(nearest_clamp, uv + apart, 0),
    depths.SampleLevel(nearest_clamp, uv - apart, 0),
    depths.SampleLevel(nearest_clamp, uv + float2(apart.x, -apart.y), 0),
    depths.SampleLevel(nearest_clamp, uv - float2(apart.x, -apart.y), 0));
  float2 nearest = max(found.xy, found.zw);
  float2 last = min(found.xy, found.zw);
  float chosen = (id.x + id.y) & 1 ? max(nearest.x, nearest.y) : min(last.x, last.y);
  return min(frame.near_distance / max(chosen, 1e-9), sky_depth);
}

// The light that clouds in front of everything solid send on, and in alpha the part that they leave of what is behind.
[numthreads(8, 8, 1)]
void CloudsCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  RWTexture2D<float2> guide = ResourceDescriptorHeap[constants.guide];
  float2 place = (id.xy + 0.5) / constants.size * float2(2, -2) + float2(-1, 1);
  float3 direction = look_direction(place);
  float depth = depth_under(id.xy, place);
  float surface = depth / dot(direction, -frame.view[2].xyz);
  float2 layer = layer_along(direction);
  float start = layer.x;
  float end = min(min(layer.y, start + 12000), depth >= sky_depth ? farthest : surface);
  if (start >= end) {
    target[id.xy] = float4(0, 0, 0, 1);
    guide[id.xy] = float2(depth, 0);
    return;
  }
  Gathered seen = {0.0.xxx, 1, 0, 0};
  float shift = frac(52.9829189 * frac(dot(id.xy + 5.588238 * (frame.step % 16), float2(0.06711056, 0.00583715))));
  // Steps grow with the distance, so that clouds around the camera are as smooth as those far away.
  const float even = 600;
  float growth = pow((end + even) / (start + even), 1.0 / constants.steps);
  float from = start;
  for (uint i = 0; i < constants.steps && seen.left > 0.01; ++i) {
    float to = (from + even) * growth - even;
    gather(seen, direction, lerp(from, to, shift), to - from);
    from = to;
  }
  float4 now = finish(seen, direction);
  float distance = seen.weights > 0 ? mean_distance(seen) : (start + end) / 2;
  if (constants.history != no_index) {
    // Where these clouds were in the last picture, as far as the same thing was behind them.
    float4 last = mul(frame.last_view_projection, float4(frame.camera + direction * distance, 1));
    float last_depth = mul(frame.last_view_projection, float4(frame.camera + direction * surface, 1)).w;
    float2 old = (last.xy / last.w * float2(0.5, -0.5) + 0.5) * constants.size - 0.5;
    if (last.w > 0 && all(old > -0.5) && all(old < constants.size - 0.5)) {
      Texture2D<float4> history = ResourceDescriptorHeap[constants.history];
      Texture2D<float2> last_guide = ResourceDescriptorHeap[constants.last_guide];
      int2 corner = int2(floor(old));
      float2 part = old - corner;
      float4 past = 0;
      float weights = 0;
      for (uint j = 0; j < 4; ++j) {
        int2 step = int2(j & 1, j >> 1);
        int2 texel = clamp(corner + step, 0, int2(constants.size) - 1);
        float before = last_guide.Load(int3(texel, 0)).x;
        bool same = depth >= sky_depth ? before >= sky_depth * 0.99 : abs(before - last_depth) < 0.1 * last_depth;
        if (same) {
          float2 both = lerp(1 - part, part, step);
          past += history.Load(int3(texel, 0)) * both.x * both.y;
          weights += both.x * both.y;
        }
      }
      if (weights > 0.05) {
        now = lerp(past / weights, now, 0.1);
      }
    }
  }
  target[id.xy] = now;
  guide[id.xy] = float2(depth, distance);
}

// The same for places that are see-through, which depth does not know: everything up to each of many distances.
[numthreads(8, 8, 1)]
void CloudVolumeCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture3D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 place = (id.xy + 0.5) / constants.size * float2(2, -2) + float2(-1, 1);
  float3 direction = look_direction(place);
  float2 layer = layer_along(direction);
  Gathered seen = {0.0.xxx, 1, 0, 0};
  float from = 0;
  for (uint i = 0; i < cloud_slices; ++i) {
    float to = slice_distance((i + 0.5) / cloud_slices);
    float start = max(from, layer.x);
    float stride = (min(to, layer.y) - start) / 2;
    if (stride > 0 && seen.left > 0.005) {
      gather(seen, direction, start + stride * 0.5, stride);
      gather(seen, direction, start + stride * 1.5, stride);
    }
    target[uint3(id.xy, i)] = finish(seen, direction);
    from = to;
  }
}

struct Corner {
  float4 position : SV_Position;
  float2 place : PLACE;
};

struct Pixel {
  float4 light : SV_Target0;
  float4 motion : SV_Target1;
};

// Lay the smaller picture of the clouds over everything solid.
Pixel CloudsPS(Corner input)
{
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  Texture2D<float4> clouds = ResourceDescriptorHeap[constants.target];
  Texture2D<float2> guides = ResourceDescriptorHeap[constants.guide];
  float2 place = input.place - frame.jitter;
  float3 direction = look_direction(place);
  float depth = min(frame.near_distance / max(depths.Load(int3(input.position.xy, 0)), 1e-9), sky_depth);
  float2 layer = layer_along(direction);
  if (layer.x >= layer.y || (depth < sky_depth && layer.x >= depth / dot(direction, -frame.view[2].xyz))) {
    discard;
  }
  float2 at = (place * float2(0.5, -0.5) + 0.5) * constants.size - 0.5;
  int2 corner = int2(floor(at));
  float2 part = at - corner;
  float4 sum = 0;
  float distance = 0;
  float weights = 0;
  for (uint i = 0; i < 4; ++i) {
    int2 step = int2(i & 1, i >> 1);
    int2 texel = clamp(corner + step, 0, int2(constants.size) - 1);
    float2 guide = guides.Load(int3(texel, 0));
    float2 both = lerp(1 - part, part, step) + 0.001;
    // Texels that ended at another surface say little about this one.
    float weight = both.x * both.y * (exp2(-16 * abs(log2(guide.x / depth))) + 1e-5);
    sum += clouds.Load(int3(texel, 0)) * weight;
    distance += guide.y * weight;
    weights += weight;
  }
  sum /= weights;
  distance /= weights;
  float4 last = mul(frame.last_view_projection, float4(frame.camera + direction * distance, 1));
  Pixel output;
  output.light = float4(sum.rgb, 1 - sum.a);
  // Where clouds are most of what shows, the pixel moves with them.
  output.motion = float4((place - last.xy / last.w) * float2(0.5, -0.5), 0, sum.a < 0.5 && last.w > 0);
  return output;
}

// The part of the sun that gets through to places in the layer, seen along its light from the lower side. The channels
// are for its lower side and for one, two and three quarters up.
[numthreads(8, 8, 1)]
void CloudShadowCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 across = constants.center + ((id.xy + 0.5) / constants.size * 2 - 1) * constants.reach;
  float3 stride = float3(frame.sun_direction.x, 0, frame.sun_direction.z) / max(frame.sun_direction.y, 0.05);
  stride = (stride + float3(0, 1, 0)) * (constants.top - constants.bottom) / constants.steps;
  uint quarter = constants.steps / 4;
  float depth = 0;
  float4 light = 1;
  for (uint i = constants.steps; i-- > 0;) {
    depth += thickness(float3(across.x, constants.bottom, across.y) + stride * (i + 0.5), false) * length(stride);
    if (i % quarter == 0) {
      light[i / quarter] = exp(-depth);
    }
  }
  target[id.xy] = light;
}
