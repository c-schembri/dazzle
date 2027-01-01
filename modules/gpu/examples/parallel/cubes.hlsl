#include <dazzle/bindings.hlsli>

struct Cube {
  float3 position;
  float size;
  float4 rotation;
  float4 color;
};

struct View {
  float4x4 projection;
  uint cubes;
};

ConstantBuffer<View> view : register(b0);

struct Varyings {
  float4 position : SV_Position;
  float3 normal : NORMAL;
  float3 color : COLOR;
};

float3 rotate(float3 v, float4 q)
{
  return v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

// 36 vertices of a unit cube, made from their number alone.
Varyings CubeVS(uint id : SV_VertexID, uint instance : SV_InstanceID)
{
  StructuredBuffer<Cube> cubes = ResourceDescriptorHeap[view.cubes];
  Cube cube = cubes[instance];
  uint face = id / 6;
  static const float2 corners[6] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
  float2 place = corners[id % 6];
  float side = face & 1 ? -1 : 1;
  uint axis = face / 2;
  float3 normal = side * float3(axis == 0, axis == 1, axis == 2);
  float3 u = float3(axis == 1, axis == 2, axis == 0);
  float3 v = cross(normal, u);
  float3 local = normal + place.x * u + place.y * v;
  Varyings output;
  float3 world = cube.position + rotate(local * cube.size, cube.rotation);
  output.position = mul(view.projection, float4(world, 1));
  output.normal = rotate(normal, cube.rotation);
  output.color = cube.color.rgb;
  return output;
}

float4 CubePS(Varyings input) : SV_Target
{
  float light = 0.25 + 0.75 * saturate(dot(normalize(input.normal), normalize(float3(0.4, 0.8, 0.5))));
  return float4(input.color * light, 1);
}
