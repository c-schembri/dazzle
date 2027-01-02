#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  uint source;
  uint bloom;
  // Grading in C++.
  uint table;
  uint next_table;
  float3 tint;
  float contrast;
  float saturation;
  float next;
};

ConstantBuffer<Constants> constants : register(b0);

struct Corner {
  float4 position : SV_Position;
  float2 place : PLACE;
};

// One triangle over the whole target, as far away as possible.
Corner ScreenVS(uint id : SV_VertexID)
{
  Corner output;
  output.place = float2(id == 1 ? 3 : -1, id == 2 ? 3 : -1);
  output.position = float4(output.place, 0, 1);
  return output;
}

struct Pixel {
  float4 light : SV_Target0;
  float2 motion : SV_Target1;
};

Pixel SkyPS(Corner input)
{
  float2 place = input.place - frame.jitter;
  float3 direction = mul(transpose((float3x3)frame.view), float3(place / frame.projection, -1));
  // Infinitely far away, only turning the camera moves it.
  float4 last = mul(frame.last_view_projection, float4(direction, 0));
  Pixel output;
  direction = normalize(direction);
  output.light = frame.transparent ? 0 : float4(through_fog(sky_color(direction), direction, 1e5), 1);
  output.motion = (place - last.xy / last.w) * float2(0.5, -0.5);
  return output;
}

// The neutral tone mapper of Khronos, which keeps the colours of materials in normal light.
// The brightest value is 1 for SDR, and more for displays that can show it.
float3 compress(float3 color, float brightest)
{
  const float start = 0.8 - 0.04;
  const float desaturation = 0.15;
  float low = min(color.r, min(color.g, color.b));
  color -= low < 0.08 ? low - 6.25 * low * low : 0.04;
  float peak = max(color.r, max(color.g, color.b));
  if (peak < start) {
    return color;
  }
  float d = brightest - start;
  float next = brightest - d * d / (peak + d - start);
  color *= next / peak;
  return lerp(color, next, 1 - 1 / (desaturation * (peak - next) + 1));
}

// What a table makes of a colour. Without one it stays as it is.
float3 look_up(uint index, float3 color)
{
  if (index == no_index) {
    return color;
  }
  Texture3D<float4> table = ResourceDescriptorHeap[index];
  float3 size;
  table.GetDimensions(size.x, size.y, size.z);
  return table.SampleLevel(linear_clamp, (color * (size - 1) + 0.5) / size, 0).rgb;
}

// Everything in Grading but the tables, before light becomes a colour.
float3 grade(float3 light)
{
  light *= constants.tint;
  const float middle = 0.18;
  if (constants.contrast != 1) {
    light = middle * pow(max(light, 0) / middle, constants.contrast);
  }
  float grey = dot(light, float3(0.2126, 0.7152, 0.0722));
  return max(lerp(grey, light, constants.saturation), 0);
}

// And the tables after that.
float3 exchange(float3 color)
{
  if (constants.table == no_index && constants.next_table == no_index) {
    return color;
  }
  // Tables end at 1. What is brighter, as only HDR shows it, takes the colour of that and keeps its brightness.
  float peak = max(1, max(color.r, max(color.g, color.b)));
  float3 encoded = to_srgb(color / peak);
  encoded = lerp(look_up(constants.table, encoded), look_up(constants.next_table, encoded), constants.next);
  return from_srgb(encoded) * peak;
}

// The curve of HDR10, for light in units of 10000 nits.
float3 to_pq(float3 light)
{
  float3 p = pow(saturate(light), 0.1593017578125);
  return pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375);
}

float4 ToneMapPS(Corner input) : SV_Target
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  float4 picture = source.Load(int3(input.position.xy, 0));
  float3 light = picture.rgb;
  float covers = 1;
  if (constants.bloom != no_index) {
    Texture2D<float4> bloom = ResourceDescriptorHeap[constants.bloom];
    light = lerp(light, bloom.SampleLevel(linear_clamp, input.position.xy / frame.output_size, 0).rgb, frame.bloom);
  }
  if (frame.transparent) {
    // Edges hold only a part of the light of what they show.
    covers = saturate(picture.a);
    light /= max(covers, 1e-3);
  }
  float exposure = frame.exposure;
  if (frame.auto_exposure != no_index) {
    StructuredBuffer<float> measured = ResourceDescriptorHeap[frame.auto_exposure];
    exposure *= measured[0];
  }
  if (frame.hdr == 3) {
    return float4(light * exposure, covers);
  }
  light = grade(light * exposure);
  if (frame.hdr) {
    float3 bright = exchange(compress(light, frame.maximum_nits / frame.paper_nits)) * frame.paper_nits;
    if (frame.hdr == 2) {
      return float4(bright / 80, covers);
    }
    const float3x3 to_rec2020 = {
      {0.627404, 0.329283, 0.043313}, {0.069097, 0.919540, 0.011362}, {0.016391, 0.088013, 0.895595}};
    return float4(to_pq(mul(to_rec2020, bright) / 10000), covers);
  }
  float3 color = exchange(compress(light, 1));
  return float4(frame.encode_srgb ? to_srgb(color) : color, covers);
}
