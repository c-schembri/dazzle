// Functions of a program for surfaces, for surfaces.cpp.
#define SURFACE_VERTEX place_vertex
#define SURFACE_PIXEL paint
#define SURFACE_CUSTOM 1
#include <dazzle/render/surface.hlsli>

struct World {
  float3 shift;
  float unused;
};

struct Paint {
  float3 color;
  // 0 uses the maps of the material, 1 these numbers, 2 what came with the vertex, 3 the values of the instance.
  uint mode;
  uint map;
  float sunlight;
  float hole;
  float through;
  float specular;
};

void place_vertex(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex)
{
  World world = dazzle::scene_constants<World>(place.last);
#ifdef GENERATED
  // A flat square of 9 by 9 vertices, 4 wide, whose height is that of the instance.
  float2 flat = float2(place.vertex % 9, place.vertex / 9) * 0.5 - 2;
  vertex.position = mul(place.transform, float4(flat.x, place.values.w, flat.y, 1));
  vertex.normal = float3(0, 1, 0);
  vertex.uv = flat;
#else
  vertex.custom[0] = dazzle::mesh_extra<float4>(place);
#endif
  vertex.position += world.shift;
}

void paint(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  Paint paint = dazzle::material_constants<Paint>(at.material);
  if (paint.mode == 0) {
    surface = dazzle::standard_surface(at);
    return;
  }
  surface.color = paint.color;
  if (paint.mode == 2) {
    surface.color = at.custom[0].rgb;
  } else if (paint.mode == 3) {
    surface.color = at.values.rgb;
  }
  if (paint.map != no_index) {
    Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(paint.map)];
    surface.color *= map.Sample(nearest_clamp, at.uv).rgb;
  }
#ifdef GREEN
  surface.color = float3(0, 0.8, 0);
#endif
  surface.sunlight = paint.sunlight;
  surface.specular = paint.specular;
  surface.translucency = surface.color * paint.through;
  // A round hole in the middle of every side.
  surface.opacity = length(at.uv - 0.5) < paint.hole ? 0 : 1;
}
