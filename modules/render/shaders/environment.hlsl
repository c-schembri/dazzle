#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  uint source;
  uint target;
  uint size;
  // Of the source, for entries that need it.
  float source_size;
  float roughness;
};

ConstantBuffer<Constants> constants : register(b0);

// Where a texel of a cube lies, seen from its middle.
float3 cube_direction(uint3 id)
{
  float2 p = (id.xy + 0.5) / constants.size * 2 - 1;
  const float3 faces[6] = {
    {1, -p.y, -p.x}, {-1, -p.y, p.x}, {p.x, 1, p.y}, {p.x, -1, -p.y}, {p.x, -p.y, 1}, {-p.x, -p.y, -1}};
  return normalize(faces[id.z]);
}

// From a picture of the whole world, with the middle straight ahead and the top above.
[numthreads(8, 8, 1)]
void UnrollCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2DArray<float4> target = ResourceDescriptorHeap[constants.target];
  float3 direction = cube_direction(id);
  float2 uv = float2(atan2(direction.x, -direction.z) / (2 * pi) + 0.5, acos(clamp(direction.y, -1, 1)) / pi);
  // Wraps around sideways, but not over the poles.
  uint width;
  uint height;
  source.GetDimensions(width, height);
  float2 place = uv * float2(width, height) - 0.5;
  int2 corner = int2(floor(place));
  float2 part = place - corner;
  float3 sum = 0;
  for (uint i = 0; i < 4; ++i) {
    int2 step = int2(i & 1, i >> 1);
    int2 texel = int2((corner.x + step.x + width) % width, clamp(corner.y + step.y, 0, int(height) - 1));
    float2 weight = lerp(1 - part, part, step);
    sum += source.Load(int3(texel, 0)).rgb * weight.x * weight.y;
  }
  target[id] = float4(clamp(sum, 0, 65000), 1);
}

// The next smaller level.
[numthreads(8, 8, 1)]
void HalveCS(uint3 id : SV_DispatchThreadID)
{
  TextureCube<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2DArray<float4> target = ResourceDescriptorHeap[constants.target];
  target[id] = source.SampleLevel(linear_clamp, cube_direction(id), 0);
}

// What a surface of some roughness mirrors, as if seen from straight ahead.
[numthreads(8, 8, 1)]
void BlurCS(uint3 id : SV_DispatchThreadID)
{
  TextureCube<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2DArray<float4> target = ResourceDescriptorHeap[constants.target];
  float3 normal = cube_direction(id);
  float3 side = normalize(cross(abs(normal.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0), normal));
  float3 other = cross(normal, side);
  float a = constants.roughness * constants.roughness;
  float texel = 4 * pi / (6 * constants.source_size * constants.source_size);
  const uint count = 64;
  float3 sum = 0;
  float weights = 0;
  for (uint i = 0; i < count; ++i) {
    float2 random = float2((i + 0.5) / count, reversebits(i) * 2.3283064365386963e-10);
    float cos_h = sqrt((1 - random.x) / (1 + (a * a - 1) * random.x));
    float sin_h = sqrt(1 - cos_h * cos_h);
    float angle = random.y * 2 * pi;
    float3 halfway = side * cos(angle) * sin_h + other * sin(angle) * sin_h + normal * cos_h;
    float3 direction = 2 * cos_h * halfway - normal;
    float facing = dot(normal, direction);
    if (facing > 0) {
      // A sample stands for a part of the sphere, and reads the level whose texels are about that large.
      float d = cos_h * cos_h * (a * a - 1) + 1;
      float density = a * a / (pi * d * d) / 4;
      float level = 0.5 * log2(1 / (count * density) / texel) + 1;
      sum += source.SampleLevel(linear_clamp, direction, max(level, 0)).rgb * facing;
      weights += facing;
    }
  }
  target[id] = float4(sum / max(weights, 1e-4), 1);
}

// Light from everywhere as a few smooth waves, as environment_waves() in src/environment.cpp finds them in a picture.
[numthreads(1, 1, 1)]
void WavesCS()
{
  TextureCube<float4> source = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<float4> target = ResourceDescriptorHeap[constants.target];
  const float scale[9] = {
    0.282095, 0.325735, 0.325735, 0.325735, 0.273137, 0.273137, 0.078848, 0.273137, 0.1365685};
  float4 sums[9] = (float4[9])0;
  for (uint face = 0; face < 6; ++face) {
    for (uint y = 0; y < constants.size; ++y) {
      for (uint x = 0; x < constants.size; ++x) {
        float3 d = cube_direction(uint3(x, y, face));
        float2 p = (float2(x, y) + 0.5) / constants.size * 2 - 1;
        // Texels near the corners cover less of the sphere.
        float area = 4 / (constants.size * constants.size * pow(1 + dot(p, p), 1.5));
        const float waves[9] = {
          0.282095,
          0.488603 * d.y,
          0.488603 * d.z,
          0.488603 * d.x,
          1.092548 * d.x * d.y,
          1.092548 * d.y * d.z,
          0.315392 * (3 * d.y * d.y - 1),
          1.092548 * d.x * d.z,
          0.546274 * (d.x * d.x - d.z * d.z)};
        float3 light = source.SampleLevel(linear_clamp, d, 0).rgb;
        for (uint i = 0; i < 9; ++i) {
          sums[i].rgb += light * (waves[i] * area);
        }
      }
    }
  }
  for (uint i = 0; i < 9; ++i) {
    target[i] = sums[i] * scale[i];
  }
}
