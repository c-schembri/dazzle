#include <dazzle/bindings.hlsli>

struct Vertex {
  float2 position;
  float2 place;
  uint color;
};

struct Constants {
  float2 scale;
  float2 offset;
  uint vertices;
  uint first;
  uint image;
  uint linear_target;
};

ConstantBuffer<Constants> constants : register(b0);

struct Varyings {
  float4 position : SV_Position;
  float4 color : COLOR;
  float2 place : PLACE;
};

Varyings ImGuiVS(uint id : SV_VertexID)
{
  StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[constants.vertices];
  Vertex vertex = vertices[constants.first + id];
  Varyings output;
  output.position = float4(vertex.position * constants.scale + constants.offset, 0, 1);
  output.color = float4(uint4(vertex.color, vertex.color >> 8, vertex.color >> 16, vertex.color >> 24) & 255) / 255;
  output.place = vertex.place;
  return output;
}

float4 ImGuiPS(Varyings input) : SV_Target
{
  Texture2D<float4> image = ResourceDescriptorHeap[constants.image];
  float4 color = input.color * image.Sample(linear_clamp, input.place);
  if (constants.linear_target) {
    color.rgb = from_srgb(color.rgb);
  }
  return color;
}
