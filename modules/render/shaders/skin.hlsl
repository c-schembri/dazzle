#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  // What SurfacePS wrote for skin.
  uint inside;
  uint skin;
};

ConstantBuffer<Constants> constants : register(b0);

struct Corner {
  float4 position : SV_Position;
  float2 place : PLACE;
};

// How much light comes out this far from where it got in, for each area, by Burley. Leaves out a constant.
float3 profile(float distance, float3 reach)
{
  return (exp(-distance / reach) + exp(-distance / (3 * reach))) / (reach * distance);
}

// The part that comes out within a distance.
float3 share_within(float distance, float3 reach)
{
  return 1 - 0.25 * exp(-distance / reach) - 0.75 * exp(-distance / (3 * reach));
}

// Spread the light that got into skin, and add what comes out.
float4 ScatterPS(Corner input) : SV_Target
{
  Texture2D<uint2> skins = ResourceDescriptorHeap[constants.skin];
  int2 pixel = int2(input.position.xy);
  uint2 skin = skins.Load(int3(pixel, 0));
  if (!skin.x) {
    discard;
  }
  Texture2D<float4> lights = ResourceDescriptorHeap[constants.inside];
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  float3 reach = max(materials[skin.x - 1].scatter, 1e-6);
  float widest = max(reach.r, max(reach.g, reach.b));
  float3 center = view_position(depths, (pixel + 0.5) / frame.size);
  float pixels = frame.projection.y * frame.size.y / 2 / -center.z;
  // Light that comes out within the same pixel needs no search.
  float own = 0.56 / pixels;
  float3 weights = share_within(own, reach);
  float3 sum = lights.Load(int3(pixel, 0)).rgb * weights;
  const uint count = 32;
  float turn = 2 * pi * frac(52.9829189 * frac(dot(pixel + 5.588238 * (frame.step % 16), float2(0.06711056, 0.00583715))));
  for (uint i = 0; i < count; ++i) {
    // The distance within which this part of the light comes out. It solves y * y * y + 3 * y = 4 * left.
    float left = 1 - (i + 0.5) / count;
    float a = pow(2 * left + sqrt(4 * left * left + 1), 1.0 / 3);
    float distance = -3 * widest * log(a - 1 / a);
    if (distance <= own) {
      continue;
    }
    float angle = turn + i * 2.3999632;
    int2 texel = pixel + int2(round(float2(cos(angle), sin(angle)) * distance * pixels));
    if (!skins.Load(int3(texel, 0)).x) {
      continue;
    }
    // Places may be farther apart than they look.
    float3 apart = view_position(depths, (texel + 0.5) / frame.size) - center;
    float3 weight = profile(max(length(apart), distance), reach) / profile(distance, widest).r / count;
    sum += lights.Load(int3(texel, 0)).rgb * weight;
    weights += weight;
  }
  float3 color = float3(skin.y & 2047, skin.y >> 11 & 2047, skin.y >> 22) / float3(2047, 2047, 1023);
  return float4(color * color * sum / weights, 0);
}
