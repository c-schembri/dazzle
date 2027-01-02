#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  uint source;
  uint target;
  uint depth;
  uint motion;
  uint history;
  // What stands for true depends on the entry.
  uint flag;
  float2 size;
  float amount;
  uint past_moves;
  uint next_moves;
};

ConstantBuffer<Constants> constants : register(b0);

float luminance(float3 color)
{
  return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// Every other pixel of a picture, every fourth and so on, as they are. What looks far around from each pixel finds them
// close together in memory here.
[numthreads(8, 8, 1)]
void PickCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float> source = ResourceDescriptorHeap[constants.source];
  RWTexture2D<float> target = ResourceDescriptorHeap[constants.target];
  target[id.xy] = source.Load(int3(id.xy << constants.flag, 0));
}

// The place of a pixel in view space, or of one beside it if it lies so many pixels away that this does not matter.
float3 position_near(Texture2D<float> depths, Texture2D<float> picked, float2 uv, float away)
{
  // At most a tenth of the way off.
  int level = min(int(log2(max(away, 1)) - 2.3), int(constants.flag));
  if (level < 1) {
    return view_position(depths, uv);
  }
  int2 last = (int2(constants.size) >> level) - 1;
  int2 place = clamp(int2(uv * constants.size + exp2(level - 1)) >> level, 0, last);
  return view_position(picked.Load(int3(place, level - 1)), ((place << level) + 0.5) / constants.size);
}

// How much of the sky nearby surfaces hide, found by walking over the depth in a few directions and measuring how
// high the horizon rises on both sides.
[numthreads(8, 8, 1)]
void OcclusionCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float> depths = ResourceDescriptorHeap[constants.depth];
  Texture2D<float> picked = ResourceDescriptorHeap[constants.source];
  RWTexture2D<float> target = ResourceDescriptorHeap[constants.target];
  float2 uv = (id.xy + 0.5) / constants.size;
  if (depths.SampleLevel(nearest_clamp, uv, 0) == 0) {
    target[id.xy] = 1;
    return;
  }
  float3 center = view_position(depths, uv);
  float3 normal = view_normal(depths, uv, center);
  float3 view = normalize(-center);

  const float radius = 1.5;
  const uint directions = 3;
  const uint steps = 6;
  // At most a quarter of the picture, or close surfaces would look everywhere.
  float reach = min(radius * frame.projection.y / -center.z / 2, 0.25);
  // Each block of 4 by 4 pixels holds 16 different values, so that SmoothCS averages all of them wherever it looks.
  uint2 cell = id.xy & 3;
  uint mixed = cell.x ^ cell.y;
  uint order = (mixed & 1) << 3 | (cell.y & 1) << 2 | (mixed & 2) | cell.y >> 1;
  float noise = (order + frac(frame.step % 64 * 0.618034)) / 16;
  float visible = 0;
  for (uint i = 0; i < directions; ++i) {
    float angle = (i + noise) * pi / directions;
    float2 along = float2(cos(angle), sin(angle));
    float2 screen = along * float2(frame.size.y / frame.size.x, -1) * reach;
    float3 slice = float3(along, 0);
    float3 axis = normalize(cross(slice, view));
    float3 flat_normal = normal - axis * dot(normal, axis);
    float size = length(flat_normal);
    float3 tangent = cross(view, axis);
    float turn = atan2(dot(flat_normal, tangent), dot(flat_normal, view));
    float2 horizon = -1;
    for (uint s = 0; s < steps; ++s) {
      float way = (s + frac(noise * 7 + 0.5)) / steps;
      way *= way;
      for (uint side = 0; side < 2; ++side) {
        float2 there = uv + screen * way * (side ? 1 : -1);
        float3 apart = position_near(depths, picked, there, reach * way * constants.size.y) - center;
        float distance = length(apart);
        if (distance > 1e-4) {
          float fade = saturate(2 - 2 * distance / radius);
          horizon[side] = max(horizon[side], lerp(-1, dot(apart / distance, view), fade));
        }
      }
    }
    // tangent points the way of side 1.
    float2 edge = acos(clamp(horizon, -1, 1)) * float2(-1, 1);
    edge.x = turn + max(edge.x - turn, -pi / 2);
    edge.y = turn + min(edge.y - turn, pi / 2);
    float2 arcs = (-cos(2 * edge - turn) + cos(turn) + 2 * edge * sin(turn)) / 4;
    visible += size * (arcs.x + arcs.y);
  }
  target[id.xy] = saturate(visible / directions);
}

// Averages the noise away among pixels of the same surface.
[numthreads(8, 8, 1)]
void SmoothCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float> source = ResourceDescriptorHeap[constants.source];
  Texture2D<float> depths = ResourceDescriptorHeap[constants.depth];
  RWTexture2D<float> target = ResourceDescriptorHeap[constants.target];
  float depth = depths.Load(int3(id.xy, 0));
  float sum = 0;
  float weights = 0;
  for (int y = -2; y <= 1; ++y) {
    for (int x = -2; x <= 1; ++x) {
      int2 place = clamp(int2(id.xy) + int2(x, y), 0, int2(constants.size) - 1);
      float weight = saturate(1 - 20 * abs(depths.Load(int3(place, 0)) / max(depth, 1e-7) - 1)) + 1e-4;
      sum += source.Load(int3(place, 0)) * weight;
      weights += weight;
    }
  }
  target[id.xy] = sum / weights;
}

float3 to_ycocg(float3 c)
{
  return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 from_ycocg(float3 c)
{
  return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Light as a picture can hold it. One pixel that is infinite or not a number would otherwise spread over a large square
// in bloom. Of a number and something that is not one, max() returns the number.
float3 sound(float3 light)
{
  return min(max(light, 0), 65504);
}

// Bright pixels count less, or one of them would flicker for many frames.
float3 tame(float3 color)
{
  return color / (1 + luminance(color));
}

// A sharper filter than linear, from five samples.
float3 sample_sharp(Texture2D<float4> image, float2 uv)
{
  float2 place = uv * constants.size;
  float2 middle = floor(place - 0.5) + 0.5;
  float2 f = place - middle;
  float2 w0 = f * (-0.5 + f * (1 - 0.5 * f));
  float2 w1 = 1 + f * f * (-2.5 + 1.5 * f);
  float2 w2 = f * (0.5 + f * (2 - 1.5 * f));
  float2 w3 = f * f * (-0.5 + 0.5 * f);
  float2 w12 = w1 + w2;
  float2 before = (middle - 1) / constants.size;
  float2 after = (middle + 2) / constants.size;
  float2 between = (middle + w2 / w12) / constants.size;
  float4 sum = 0;
  sum += float4(image.SampleLevel(linear_clamp, float2(between.x, before.y), 0).rgb, 1) * w12.x * w0.y;
  sum += float4(image.SampleLevel(linear_clamp, float2(before.x, between.y), 0).rgb, 1) * w0.x * w12.y;
  sum += float4(image.SampleLevel(linear_clamp, between, 0).rgb, 1) * w12.x * w12.y;
  sum += float4(image.SampleLevel(linear_clamp, float2(after.x, between.y), 0).rgb, 1) * w3.x * w12.y;
  sum += float4(image.SampleLevel(linear_clamp, float2(between.x, after.y), 0).rgb, 1) * w12.x * w3.y;
  return max(sum.rgb / sum.w, 0);
}

// Blends each frame, whose samples lie a little elsewhere every time, into what earlier ones found.
[numthreads(8, 8, 1)]
void AntialiasCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  Texture2D<float2> motions = ResourceDescriptorHeap[constants.motion];
  Texture2D<float> depths = ResourceDescriptorHeap[constants.depth];
  Texture2D<float4> history = ResourceDescriptorHeap[constants.history];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  // The picture may be drawn smaller than it is shown. Places count in pixels that were drawn.
  float2 uv = (id.xy + 0.5) / constants.size;
  float2 place = uv * frame.size;
  float2 ratio = constants.size / frame.size;
  float2 shift = frame.jitter * float2(0.5, -0.5) * frame.size;
  int2 last = int2(frame.size) - 1;
  float3 now = 0;
  float weights = 0;
  float best = 0;
  float3 mean = 0;
  float3 square = 0;
  float covers = 0;
  float2 covered = float2(1, 0);
  float nearest = -1;
  int2 nearest_place = int2(place);
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      int2 sample_place = clamp(int2(place) + int2(x, y), 0, last);
      float4 found = source.Load(int3(sample_place, 0));
      float3 raw = tame(sound(found.rgb));
      // How near this sample really lies to the middle of the finished pixel.
      float2 apart = (sample_place + 0.5 - shift - place) * ratio;
      float weight = exp(-2.3 * dot(apart, apart));
      now += raw * weight;
      weights += weight;
      covers += found.a * weight;
      covered = float2(min(covered.x, found.a), max(covered.y, found.a));
      best = max(best, weight);
      float3 color = to_ycocg(raw);
      mean += color;
      square += color * color;
      float depth = depths.Load(int3(sample_place, 0));
      if (depth > nearest) {
        nearest = depth;
        nearest_place = sample_place;
      }
    }
  }
  // Soft surfaces show other pixels in each picture, and few of them where they are thin. So nine are too few to know
  // what is here. In a picture with a background alpha marks them, and in others the mix of things and nothing does.
  float samples = 9;
  float tolerance = 1.25;
  float2 range = float2(1, 0);
  for (uint i = 0; i < 9; ++i) {
    // Each reads four pixels, and this one begins with the pixel two to the left and two above.
    float2 four = (floor(place) + 0.75 + 2 * (float2(i % 3, i / 3) - 1)) / frame.size;
    float4 alphas = source.GatherAlpha(nearest_clamp, four);
    range.x = min(range.x, min(min(alphas.x, alphas.y), min(alphas.z, alphas.w)));
    range.y = max(range.y, max(max(alphas.x, alphas.y), max(alphas.z, alphas.w)));
  }
  if (range.x < 0.9 && (!frame.transparent || range.y > 0.1)) {
    for (int far_y = -2; far_y <= 2; ++far_y) {
      for (int far_x = -2; far_x <= 2; ++far_x) {
        if (max(abs(far_x), abs(far_y)) < 2) {
          continue;
        }
        int2 sample_place = clamp(int2(place) + int2(far_x, far_y), 0, last);
        float4 found = source.Load(int3(sample_place, 0));
        float3 color = to_ycocg(tame(sound(found.rgb)));
        mean += color;
        square += color * color;
        covered = float2(min(covered.x, found.a), max(covered.y, found.a));
        float depth = depths.Load(int3(sample_place, 0));
        if (depth > nearest && found.a < 0.9) {
          nearest = depth;
          nearest_place = sample_place;
        }
      }
    }
    samples = 25;
    tolerance = 1.75;
  }
  float2 motion = motions.Load(int3(nearest_place, 0));
  RWTexture2D<float2> next_moves = ResourceDescriptorHeap[constants.next_moves];
  next_moves[id.xy] = motion;
  uv -= motion;
  if (!constants.flag || any(uv < 0) || any(uv > 1)) {
    float4 found = source.Load(int3(place, 0));
    target[id.xy] = float4(sound(found.rgb), found.a);
    return;
  }
  now /= max(weights, 1e-5);
  mean /= samples;
  float3 spread = sqrt(max(square / samples - mean * mean, 0)) * tolerance;
  float3 past = to_ycocg(tame(sample_sharp(history, uv)));
  // What the past shows must be something that is still around here, or it would leave a trail.
  float3 apart = past - mean;
  float3 units = abs(apart / max(spread, 1e-5));
  float far = max(units.x, max(units.y, units.z));
  past = from_ycocg(far > 1 ? mean + apart / far : past);
  // Where something else went by in the last picture, the past knows nothing of what is here now. Few pixels of a
  // swaying meadow move together, so small differences do not count.
  Texture2D<float2> past_moves = ResourceDescriptorHeap[constants.past_moves];
  float2 differs = (past_moves.SampleLevel(nearest_clamp, uv, 0) - motion) * constants.size;
  float fresh = saturate(0.2 * length(differs) - 0.6);
  // And small quick things show only briefly. Soft surfaces have an alpha of a half.
  if (!frame.transparent) {
    fresh = max(fresh, saturate(1 - 2 * min(covered.x, history.SampleLevel(linear_clamp, uv, 0).a)));
  }
  // Samples far from this pixel say little about it.
  float strength = lerp(0.1, 0.9, fresh) * best;
  float3 color = lerp(past, now, strength);
  float past_covers = clamp(history.SampleLevel(linear_clamp, uv, 0).a, covered.x, covered.y);
  covers = lerp(past_covers, covers / max(weights, 1e-5), strength);
  target[id.xy] = float4(color / max(1 - luminance(color), 1e-4), covers);
}

// Half the size, with a wide filter that does not flicker. The first step tames single bright pixels.
[numthreads(8, 8, 1)]
void ShrinkCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 uv = (id.xy + 0.5) / constants.size;
  float2 texel = 0.5 / constants.size;
  float3 sum = 0;
  float weights = 0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      float3 color = sound(source.SampleLevel(linear_clamp, uv + float2(x, y) * texel * 1.5, 0).rgb);
      float weight = (2 - abs(x)) * (2 - abs(y));
      weight /= constants.flag ? 1 + luminance(color) * frame.exposure : 1;
      sum += color * weight;
      weights += weight;
    }
  }
  target[id.xy] = float4(sum / weights, 1);
}

// Adds a smaller level, smoothed, to this one.
[numthreads(8, 8, 1)]
void GrowCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  float2 uv = (id.xy + 0.5) / constants.size;
  float2 texel = 1 / constants.size;
  float3 sum = 0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      float weight = (2 - abs(x)) * (2 - abs(y)) / 16.0;
      sum += source.SampleLevel(linear_clamp, uv + float2(x, y) * texel, 0).rgb * weight;
    }
  }
  target[id.xy] = float4(lerp(target[id.xy].rgb, sum, constants.amount), 1);
}

static const float darkest = -12;
static const float brightest = 16;

// Counts pixels by the logarithm of their brightness.
[numthreads(8, 8, 1)]
void HistogramCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<uint> bins = ResourceDescriptorHeap[constants.target];
  if (any(id.xy >= uint2(constants.size))) {
    return;
  }
  float light = log2(max(luminance(source.Load(int3(id.xy, 0)).rgb), 1e-8));
  uint bin = uint(saturate((light - darkest) / (brightest - darkest)) * 127);
  InterlockedAdd(bins[bin], 1);
}

// Moves the exposure towards what makes the middle of the histogram a middle grey, and clears the histogram.
[numthreads(1, 1, 1)]
void ExposureCS()
{
  RWStructuredBuffer<uint> bins = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<float> exposure = ResourceDescriptorHeap[constants.target];
  uint total = 0;
  uint i;
  for (i = 0; i < 128; ++i) {
    total += bins[i];
  }
  // Leave out the darkest half and the brightest twentieth.
  float low = total * 0.5;
  float high = total * 0.95;
  float seen = 0;
  float sum = 0;
  for (i = 0; i < 128; ++i) {
    float begin = max(seen, low);
    seen += bins[i];
    float count = max(min(seen, high) - begin, 0);
    sum += count * (darkest + (i + 0.5) / 127 * (brightest - darkest));
    bins[i] = 0;
  }
  float wanted = log2(0.18) - sum / max(high - low, 1);
  float old = log2(max(exposure[0], 1e-8));
  exposure[0] = exp2(constants.flag ? lerp(old, wanted, constants.amount) : wanted);
}
