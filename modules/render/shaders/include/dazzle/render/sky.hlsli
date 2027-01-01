#pragma once
// A sky of the program. Include this in a file of your own, and name your function first:
//
//   #define SKY_COLOR evening
//   #include <dazzle/render/sky.hlsli>
//
//   float3 evening(float3 direction, bool seen) { ... }
//
// It gives the light from a direction with length 1. Seen is true for what the camera sees, and false for the light on
// surfaces and what they mirror. Leave the disc of the sun out of the latter, because Scene::sun already shines. It must
// not use the sky functions of Dazzle, which ask this one. scene_constants<T>() tells it the time and the weather.
// dazzle_add_sky() compiles the file, and Renderer::create_sky_shader() takes the result.
#include <dazzle/render/scene.hlsli>

float3 SKY_COLOR(float3 direction, bool seen);

namespace dazzle {

struct SkyConstants {
  uint target;
  uint size;
};

ConstantBuffer<SkyConstants> sky_pass : register(b0);

struct SkyCorner {
  float4 position : SV_Position;
  float2 place : PLACE;
};

struct SkyPixel {
  float4 light : SV_Target0;
  float2 motion : SV_Target1;
};

} // namespace dazzle

dazzle::SkyPixel SkyPS(dazzle::SkyCorner input)
{
  using namespace dazzle;
  float2 place = input.place - frame.jitter;
  float3 direction = mul(transpose((float3x3)frame.view), float3(place / frame.projection, -1));
  // Infinitely far away, only turning the camera moves it.
  float4 last = mul(frame.last_view_projection, float4(direction, 0));
  SkyPixel output;
  direction = normalize(direction);
  output.light = frame.transparent ? 0 : float4(through_fog(SKY_COLOR(direction, true), direction, 1e5), 1);
  output.motion = (place - last.xy / last.w) * float2(0.5, -0.5);
  return output;
}

[numthreads(8, 8, 1)]
void SkyCS(uint3 id : SV_DispatchThreadID)
{
  using namespace dazzle;
  RWTexture2DArray<float4> target = ResourceDescriptorHeap[sky_pass.target];
  float2 p = (id.xy + 0.5) / sky_pass.size * 2 - 1;
  const float3 faces[6] = {
    {1, -p.y, -p.x}, {-1, -p.y, p.x}, {p.x, 1, p.y}, {p.x, -1, -p.y}, {p.x, -p.y, 1}, {-p.x, -p.y, -1}};
  target[id] = float4(clamp(SKY_COLOR(normalize(faces[id.z]), false), 0, 65000), 1);
}
