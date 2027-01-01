#include <dazzle/bindings.hlsli>

struct Constants {
  uint source;
  uint target;
  uint value;
  uint extra;
};

ConstantBuffer<Constants> constants : register(b0);

struct Color {
  float4 color;
};

ConstantBuffer<Color> uniforms : register(b1);

[numthreads(1, 1, 1)]
void MultiplyCS(uint3 id : SV_DispatchThreadID)
{
  StructuredBuffer<uint> source = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  target[id.x] = source[id.x] * constants.value + constants.extra;
}

// Read one texel of each of many textures.
[numthreads(1, 1, 1)]
void GatherCS(uint3 id : SV_DispatchThreadID)
{
  StructuredBuffer<uint> textures = ResourceDescriptorHeap[constants.source];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  Texture2D<float4> image = ResourceDescriptorHeap[NonUniformResourceIndex(textures[id.x])];
  target[id.x] = uint(image.SampleLevel(nearest_clamp, 0.5, 0).r * 255 + 0.5);
}

[numthreads(8, 8, 1)]
void AddColorCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> source = ResourceDescriptorHeap[constants.source];
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  target[id.xy] = source[id.xy] + uniforms.color;
}

// A triangle that covers everything.
float4 FullVS(uint id : SV_VertexID) : SV_Position
{
  return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, asfloat(constants.extra), 1);
}

// The left half only.
float4 HalfVS(uint id : SV_VertexID) : SV_Position
{
  float2 corner = float2(id & 1, id >> 1);
  return float4(corner.x - 1, corner.y * 2 - 1, 0.5, 1);
}

float4 UniformPS() : SV_Target
{
  return uniforms.color;
}

// The constant as a shade of red.
float4 ValuePS() : SV_Target
{
  return float4(constants.value / 255.0, 0, 0, 1);
}

// Indirect draws replace the first constant, so this shows which draw it was.
float4 FirstPS() : SV_Target
{
  return float4(constants.source / 255.0, 0, 0, 1);
}

float4 SamplePS(float4 position : SV_Position) : SV_Target
{
  Texture2D<float4> image = ResourceDescriptorHeap[constants.source];
  return image.Load(int3(position.xy, 0));
}

struct Vertex {
  float2 position : POSITION;
  float4 color : COLOR;
};

struct Varyings {
  float4 position : SV_Position;
  float4 color : COLOR;
};

Varyings VertexVS(Vertex vertex)
{
  Varyings output;
  output.position = float4(vertex.position, 0.5, 1);
  output.color = vertex.color;
  return output;
}

float4 VertexPS(Varyings input) : SV_Target
{
  return input.color;
}

[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void FullMS(uint id : SV_GroupThreadID, out vertices Varyings corners[3], out indices uint3 triangles[1])
{
  SetMeshOutputCounts(3, 1);
  corners[id].position = float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.5, 1);
  corners[id].color = float4(0, 1, 0, 1);
  triangles[0] = uint3(0, 1, 2);
}
