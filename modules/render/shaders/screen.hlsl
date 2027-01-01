#include "scene.hlsli"

struct Constants {
  uint source;
  uint bloom;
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
  output.light = float4(sky_color(normalize(direction)), 1);
  output.motion = (place - last.xy / last.w) * float2(0.5, -0.5);
  return output;
}

// The neutral tone mapper of Khronos, which keeps the colours of materials in normal light.
float3 compress(float3 color)
{
  const float start = 0.8 - 0.04;
  const float desaturation = 0.15;
  float low = min(color.r, min(color.g, color.b));
  color -= low < 0.08 ? low - 6.25 * low * low : 0.04;
  float peak = max(color.r, max(color.g, color.b));
  if (peak < start) {
    return color;
  }
  float d = 1 - start;
  float next = 1 - d * d / (peak + d - start);
  color *= next / peak;
  return lerp(color, next, 1 - 1 / (desaturation * (peak - next) + 1));
}

float4 ToneMapPS(Corner input) : SV_Target
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  float3 light = source.Load(int3(input.position.xy, 0)).rgb;
  if (constants.bloom != no_index) {
    Texture2D<float4> bloom = ResourceDescriptorHeap[constants.bloom];
    light = lerp(light, bloom.SampleLevel(linear_clamp, input.position.xy / frame.size, 0).rgb, frame.bloom);
  }
  float exposure = frame.exposure;
  if (frame.auto_exposure != no_index) {
    StructuredBuffer<float> measured = ResourceDescriptorHeap[frame.auto_exposure];
    exposure *= measured[0];
  }
  float3 color = compress(light * exposure);
  return float4(frame.encode_srgb ? to_srgb(color) : color, 1);
}
