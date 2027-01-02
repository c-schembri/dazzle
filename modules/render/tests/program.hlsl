// What a program draws by itself, for program.cpp.
#ifdef WATER
#define SURFACE_PIXEL water
#include <dazzle/render/surface.hlsli>

// Shows what is behind it a little to the right, without red.
void water(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  float2 shifted = at.pixel + float2(0.25 * dazzle::frame.size.x, 0);
  surface.color = 0;
  surface.opacity = 1;
  surface.emission = dazzle::light_behind(shifted) * float3(0, 1, 1);
  // Blue says how deep it is, where there is a ground at all.
  float deep = dazzle::depth_behind(at.pixel) - at.depth;
  surface.emission.b = deep < 100 ? deep * 0.1 : 0;
}

#elif defined(SKY)
#define SKY_COLOR evening
#include <dazzle/render/sky.hlsli>

// Red from the east, in the strength that the program wants, and green where only the camera looks.
float3 evening(float3 direction, bool seen)
{
  float strength = dazzle::scene_constants<float>();
#ifdef SECOND
  return float3(0, 0, strength);
#else
  return float3(strength * saturate(direction.x), seen ? 0.5 : 0, 0);
#endif
}

#elif defined(MESH)
#include <dazzle/render/scene.hlsli>

struct Place {
  uint vertices;
  uint extra;
  uint first_vertex;
  uint first_extra;
  uint extra_stride;
};

ConstantBuffer<Place> mesh_place : register(b0);

struct Colored {
  float4 position : SV_Position;
  float3 color : COLOR;
};

// A mesh of the renderer right on the screen, in the colours of its extra data.
Colored MeshVS(uint id : SV_VertexID)
{
  StructuredBuffer<dazzle::Vertex> vertices = ResourceDescriptorHeap[mesh_place.vertices];
  ByteAddressBuffer extra = ResourceDescriptorHeap[mesh_place.extra];
  Colored output;
  output.position = float4(vertices[mesh_place.first_vertex + id].position, 1);
  output.color = extra.Load<float3>(mesh_place.first_extra + id * mesh_place.extra_stride);
  return output;
}

float4 MeshPS(Colored input) : SV_Target
{
  return float4(input.color, 1);
}

#else
#include <dazzle/render/lighting.hlsli>

struct Constants {
  float4 place;
  float4 color;
  float depth;
  uint lit;
};

ConstantBuffer<Constants> constants : register(b0);

struct Corner {
  float4 position : SV_Position;
};

// A rectangle on the screen.
Corner RectVS(uint id : SV_VertexID)
{
  float2 corner = float2(id == 1 || id == 3 || id == 5, id == 2 || id == 3 || id == 4);
  if (id == 3) {
    corner = float2(0, 1);
  } else if (id == 4) {
    corner = float2(1, 0);
  } else if (id == 5) {
    corner = float2(1, 1);
  }
  Corner output;
  output.position = float4(lerp(constants.place.xy, constants.place.zw, corner), constants.depth, 1);
  return output;
}

struct Pixel {
  float4 light : SV_Target0;
  float2 motion : SV_Target1;
};

Pixel RectPS(Corner input)
{
  using namespace dazzle;
  Pixel output;
  output.motion = 0;
  output.light = constants.color;
  if (constants.lit) {
    // A floor at height zero, seen from straight above.
    SurfacePoint at = (SurfacePoint)0;
    float2 place = (input.position.xy / frame.size * float2(2, -2) + float2(-1, 1)) / frame.projection;
    float3 direction = mul(transpose((float3x3)frame.view), float3(place, -1));
    at.distance = frame.camera.y / max(-direction.y, 1e-3) * length(direction);
    at.world = frame.camera + normalize(direction) * at.distance;
    at.normal = float3(0, 1, 0);
    at.tangent = float4(1, 0, 0, 1);
    at.view = -normalize(direction);
    at.depth = frame.camera.y;
    at.pixel = input.position.xy;
    dazzle::Surface surface = (dazzle::Surface)0;
    surface.color = constants.color.rgb;
    surface.normal = at.normal;
    surface.roughness = 1;
    surface.occlusion = 1;
    surface.sunlight = 1;
    Lit lit = light_on(surface, at, 1);
    output.light.rgb = through_fog(lit.light + lit.inside * lit.inner_color, -at.view, at.distance);
  }
  return output;
}

float4 FlatPS(Corner input) : SV_Target
{
  return constants.color;
}
#endif
