#include "scene.hlsli"

struct Constants {
  uint source;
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

float4 SkyPS(Corner input) : SV_Target
{
  float3 direction = float3(input.place / frame.projection, -1);
  return float4(sky_color(normalize(mul(transpose((float3x3)frame.view), direction))), 1);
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
  float3 color = compress(source.Load(int3(input.position.xy, 0)).rgb * frame.exposure);
  return float4(frame.encode_srgb ? to_srgb(color) : color, 1);
}
