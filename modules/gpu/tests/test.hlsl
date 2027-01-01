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

// Covers one of four columns, which the second constant picks.
float4 ShiftVS(uint id : SV_VertexID) : SV_Position
{
  float left = constants.target * 0.5 - 1;
  // Wide enough at the height of the only row, and no wider than a column there.
  float2 corners[3] = {{left, -1}, {left + 0.5, -1}, {left + 0.25, 3}};
  return float4(corners[id], 0.5, 1);
}

// A column of 8 for each instance, in a colour of its own.
void ColumnVS(uint id : SV_VertexID, uint number : INSTANCE, out float4 position : SV_Position, out float4 color : COLOR)
{
  float left = number / 4.0 - 1;
  float2 corners[3] = {{left, -1}, {left + 0.25, -1}, {left + 0.125, 3}};
  position = float4(corners[id], 0.5, 1);
  color = float4(number * 10 / 255.0, constants.value / 255.0, 0, 1);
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

// Every indirect draw has a value of its own.
float4 FirstPS() : SV_Target
{
  return float4(draw_constant / 255.0, 0, 0, 1);
}

// The pixel it runs for. Blocks that are shaded at once all get that of their middle.
float4 PlacePS(float4 position : SV_Position) : SV_Target
{
  return float4(floor(position.xy) / 255.0, 0, 1);
}

float4 SecondPS() : SV_Target
{
  return float4(constants.target / 255.0, 0, 0, 1);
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

// A strip of full meshlets, as large as they may be: 64 vertices and 124 triangles, half of which have no area. The
// amplification shader runs in two groups of 32 threads, which start 32 meshes each.
struct StripPayload {
  uint first;
  uint places[32];
};

groupshared StripPayload strips;
groupshared uint strip_count;

[numthreads(32, 1, 1)]
void StripsAS(uint index : SV_GroupIndex, uint group : SV_GroupID)
{
  if (index == 0) {
    strip_count = 0;
    strips.first = group * 32;
  }
  GroupMemoryBarrierWithGroupSync();
  if (group < 2) {
    uint slot;
    InterlockedAdd(strip_count, 1, slot);
    strips.places[slot] = index;
  }
  GroupMemoryBarrierWithGroupSync();
  DispatchMesh(strip_count, 1, 1, strips);
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void StripsMS(
  uint index : SV_GroupIndex,
  uint group : SV_GroupID,
  in payload StripPayload input,
  out vertices Varyings corners[64],
  out indices uint3 triangles[124])
{
  SetMeshOutputCounts(64, 124);
  float place = (input.first + input.places[group] + (index >> 1) / 31.0) / 32 - 1;
  corners[index].position = float4(place, index & 1 ? 1 : -1, 0.5, 1);
  corners[index].color = float4(0, 1, 0, 1);
  for (uint i = index; i < 124; i += 64) {
    triangles[i] = i < 62 ? uint3(i, i + 1, i + 2) : uint3(0, 0, 0);
  }
}

// One pixel of 16 for each mesh shader. The constant holds the pixel in its second byte and how many there are in the
// first. Nothing here can run for long, whatever the constant is.
struct CellPayload {
  uint constant;
};

groupshared CellPayload cells;

[numthreads(1, 1, 1)]
void CellsAS()
{
  cells.constant = draw_constant;
  DispatchMesh(draw_constant & 3, 1, 1, cells);
}

Varyings cell(uint place, uint seen, uint vertex)
{
  Varyings corner;
  float left = (place % 16) / 8.0 - 1;
  corner.position = float4(left + (vertex & 1) / 8.0, vertex & 2 ? 1 : -1, 0.5, 1);
  // What the amplification and the mesh shader found.
  corner.color = float4((seen >> 16 & 255) / 255.0, (draw_constant >> 16 & 255) / 255.0, 0, 1);
  return corner;
}

[outputtopology("triangle")]
[numthreads(4, 1, 1)]
void CellsMS(
  uint id : SV_GroupThreadID,
  uint group : SV_GroupID,
  in payload CellPayload input,
  out vertices Varyings corners[4],
  out indices uint3 triangles[2])
{
  SetMeshOutputCounts(4, 2);
  corners[id] = cell((input.constant >> 8) + group, input.constant, id);
  if (id < 2) {
    triangles[id] = uint3(id, id + 1, id + 2);
  }
}

[outputtopology("triangle")]
[numthreads(4, 1, 1)]
void AloneMS(
  uint id : SV_GroupThreadID,
  uint group : SV_GroupID,
  out vertices Varyings corners[4],
  out indices uint3 triangles[2])
{
  SetMeshOutputCounts(4, 2);
  corners[id] = cell((draw_constant >> 8) + group, draw_constant, id);
  if (id < 2) {
    triangles[id] = uint3(id, id + 1, id + 2);
  }
}
