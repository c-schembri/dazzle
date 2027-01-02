#pragma once
// The shaders that draw surfaces. Include this in a file of your own to change what surfaces look like or where their
// vertices are, and name your functions first:
//
//   #define SURFACE_VERTEX sway
//   #define SURFACE_PIXEL leaf
//   #include <dazzle/render/surface.hlsli>
//
//   void sway(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex) { ... }
//   void leaf(dazzle::SurfacePoint at, inout dazzle::Surface surface) { ... }
//
// Either may be missing. dazzle_add_surface() compiles the file, and Renderer::create_surface_shader() takes the result.
// The same two functions run for depth, all shadows and the picture. They must depend on nothing but what they are given.
#include <dazzle/render/lighting.hlsli>
#include <dazzle/render/pose.hlsli>

namespace dazzle {

// A vertex in the world.
struct SurfaceVertex {
  float3 position;
  float3 normal;
  // Along u, with the side of v in w.
  float4 tangent;
  float2 uv;
#if SURFACE_CUSTOM
  // For SurfacePoint::custom. Nothing until the function fills it.
  float4 custom[SURFACE_CUSTOM];
#endif
};

// Which vertex it is.
struct VertexPlace {
  // Its number in the mesh, which is what the indices hold.
  uint vertex;
  // The number of the instance in its InstanceSet or Scene::instances, and its values.
  uint instance;
  float4 values;
  // From the mesh to the world, and the place in the mesh, with joints and morph targets, if the mesh has vertices.
  float3x4 transform;
  float3 position;
  // This call is about the last picture: use scene_constants<T>(last), and things move as they should.
  bool last;
  // For material_constants() and mesh_extra().
  uint material;
  uint mesh;
};

// MeshDesc::extra of a vertex.
template <typename T>
T mesh_extra(VertexPlace place)
{
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  ByteAddressBuffer all = ResourceDescriptorHeap[frame.extras];
  Mesh mesh = meshes[place.mesh];
  return all.Load<T>(mesh.first_extra + place.vertex * mesh.extra_stride);
}

} // namespace dazzle

#ifdef SURFACE_VERTEX
void SURFACE_VERTEX(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex);
#endif
#ifdef SURFACE_PIXEL
void SURFACE_PIXEL(dazzle::SurfacePoint at, inout dazzle::Surface surface);
#endif

namespace dazzle {

struct SurfaceConstants {
  // 0 for the camera, then the cascades of the sun, then the maps of the lights.
  uint view;
};

ConstantBuffer<SurfaceConstants> surface_pass : register(b0);

struct Corner {
  // Exact, because the depth and the surface pass must agree.
  precise float4 position : SV_Position;
  float3 world : WORLD;
  float3 normal : NORMAL;
  float4 tangent : TANGENT;
  float2 uv : UV;
  nointerpolation uint material : MATERIAL;
  nointerpolation float fade : FADE;
  // Without jitter, now and in the last frame.
  float3 now : NOW;
  float3 last : LAST;
#ifdef SURFACE_PIXEL
  nointerpolation uint instance : NUMBER;
  nointerpolation float4 values : VALUES;
#endif
#if SURFACE_CUSTOM
  float4 custom[SURFACE_CUSTOM] : CUSTOM;
#endif
};

struct Pixel {
  float4 light : SV_Target0;
  float2 motion : SV_Target1;
#ifdef SKIN
  // Light that enters skin, and what it is like there: the material plus 1, and its colour.
  float4 inside : SV_Target2;
  uint2 skin : SV_Target3;
#endif
};

// A place on a texture. Once moved, it no longer changes evenly from pixel to pixel, so it brings along how it did.
struct Place {
  float2 uv;
  float2 right;
  float2 down;
  bool moved;
};

float4 sample_map(uint map, Place place)
{
  if (map == no_index) {
    return 1;
  }
  Texture2D<float4> image = ResourceDescriptorHeap[NonUniformResourceIndex(map)];
  if (place.moved) {
    return image.SampleGrad(anisotropic_repeat, place.uv, place.right, place.down);
  }
  return image.SampleBias(anisotropic_repeat, place.uv, frame.mip_bias);
}

Place place_at(float2 uv)
{
  Place place = {uv, 0.0.xx, 0.0.xx, false};
  return place;
}

// Carvings of a material, seen from a direction or lit from one. Both directions are along the tangent, the third axis
// and the normal.
struct Relief {
  uint map;
  float level;
  // How far down the map goes, as a part of the texture along each side.
  float2 scale;
  // Where the look ends, from 0 at the surface to 1 at the bottom.
  float depth;
};

float relief_depth(Relief relief, float2 uv)
{
  Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(relief.map)];
  return 1 - map.SampleLevel(linear_repeat, uv, relief.level).r;
}

Relief relief_of(Material material, float2 uv)
{
  Relief relief = {material.height_map, 0, 0.0.xx, 0};
  if (relief.map == no_index) {
    return relief;
  }
  Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(relief.map)];
  float2 size;
  float levels;
  map.GetDimensions(0, size.x, size.y, levels);
  relief.level = max(map.CalculateLevelOfDetail(linear_repeat, uv) + frame.mip_bias, 0);
  // Far away it is less deep than a pixel. Let it sink into the surface before that.
  float pixels = material.height * size.x * exp2(-relief.level);
  relief.scale = material.height * smoothstep(0.5, 2, pixels) * float2(1, size.x / size.y);
  return relief;
}

// Follow the view into the carvings until it meets them.
float2 look_into(inout Relief relief, float2 uv, float3 view)
{
  float2 across = float2(-view.x, view.y) / max(view.z, 0.15) * relief.scale;
  uint steps = uint(lerp(40, 10, saturate(view.z)));
  float last_gap = relief_depth(relief, uv);
  for (uint i = 1; i <= steps; ++i) {
    float depth = float(i) / steps;
    float gap = relief_depth(relief, uv + across * depth) - depth;
    if (gap <= 0) {
      // Somewhere since the last step it went under. Take both for the ends of a straight slope.
      relief.depth = depth - -gap / max(last_gap - gap, 1e-5) / steps;
      return uv + across * relief.depth;
    }
    last_gap = gap;
  }
  relief.depth = 1;
  return uv + across;
}

// The part of the light that other carvings let through to a place among them.
float relief_light(Relief relief, float2 uv, float3 light)
{
  if (relief.scale.x <= 0 || relief.depth <= 0 || light.z <= 0) {
    return 1;
  }
  float2 across = float2(light.x, -light.y) / max(light.z, 0.15) * relief.scale * relief.depth;
  const uint steps = 16;
  float blocked = 0;
  for (uint i = 1; i < steps; ++i) {
    float part = float(i) / steps;
    float above = relief.depth * (1 - part) - relief_depth(relief, uv + across * part);
    // The farther away an edge is, the softer its shadow.
    blocked = max(blocked, above / (0.02 + 0.15 * part * relief.depth));
  }
  return saturate(1 - blocked);
}

// What the maps of a material say. The relief of a height map only works in pixel shaders.
Surface standard_surface(SurfacePoint at)
{
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Material material = materials[at.material];
  Surface surface = plain_surface(at);
  Place place = place_at(at.uv);
  float3x3 axes = 0;
  if (material.normal_map != no_index || material.height_map != no_index) {
    float3 tangent = normalize(at.tangent.xyz - at.normal * dot(at.normal, at.tangent.xyz));
    axes = float3x3(tangent, cross(at.normal, tangent) * at.tangent.w, at.normal);
  }
  Relief relief = relief_of(material, at.uv);
  if (relief.scale.x > 0) {
    place.right = ddx(at.uv) * exp2(frame.mip_bias);
    place.down = ddy(at.uv) * exp2(frame.mip_bias);
    place.moved = true;
    place.uv = look_into(relief, at.uv, mul(axes, at.view));
    surface.sunlight = relief_light(relief, place.uv, mul(axes, frame.sun_direction));
  }
  float4 color = sample_map(material.color_map, place);
  float3 about = sample_map(material.surface_map, place).rgb;
  surface.color *= color.rgb;
  surface.translucency *= color.rgb;
  surface.opacity *= color.a;
  surface.emission *= sample_map(material.emission_map, place).rgb;
  if (material.normal_map != no_index) {
    float2 slope = sample_map(material.normal_map, place).xy * 2 - 1;
    surface.normal = normalize(mul(float3(slope, sqrt(saturate(1 - dot(slope, slope)))), axes));
  }
  surface.occlusion = about.r;
  surface.roughness *= about.g;
  surface.metalness *= about.b;
  return surface;
}

// Note how many texels across a texture this pixel could show.
void measure_detail(uint material, float2 uv)
{
  float right = length(ddx(uv));
  float down = length(ddy(uv));
  // Anisotropic filtering goes by the shorter side, up to a point.
  float step = max(min(right, down), max(right, down) / 16);
  if (step > 0) {
    RWStructuredBuffer<uint> detail = ResourceDescriptorHeap[frame.detail];
    InterlockedMax(detail[material], uint(min(exp2(-frame.mip_bias) / step, 1e6)));
  }
}

SurfacePoint point_of(Corner input, bool front)
{
  SurfacePoint at;
  at.world = input.world;
  at.normal = normalize(input.normal) * (front ? 1 : -1);
  float3 apart = frame.camera - input.world;
  at.view = normalize(apart);
  at.distance = length(apart);
  at.depth = -mul(frame.view, float4(input.world, 1)).z;
  at.tangent = input.tangent;
  at.uv = input.uv;
  at.pixel = input.position.xy;
  at.front = front;
  at.material = input.material;
#ifdef SURFACE_PIXEL
  at.instance = input.instance;
  at.values = input.values;
#else
  at.instance = 0;
  at.values = 0;
#endif
#if SURFACE_CUSTOM
  at.custom = input.custom;
#endif
  return at;
}

// Whether this pixel is one of those that show something that fades.
bool fades_in(Corner input)
{
  if (input.fade == 1) {
    return true;
  }
  float noise = pixel_noise(input.position.xy);
  return input.fade > 0 ? noise < input.fade : noise >= -input.fade;
}

Surface surface_at(SurfacePoint at)
{
#ifdef SURFACE_PIXEL
  Surface surface = plain_surface(at);
  SURFACE_PIXEL(at, surface);
  surface.normal = normalize(surface.normal);
  return surface;
#else
  return standard_surface(at);
#endif
}

} // namespace dazzle

dazzle::Corner SurfaceVS(uint id : SV_VertexID, uint4 number : INSTANCE)
{
  using namespace dazzle;
  StructuredBuffer<dazzle::Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  Which which = {number.x, number.y, number.z, asfloat(number.w)};
  dazzle::Instance instance = instance_of(which);
  float3 last_position;
  dazzle::Vertex source = posed_vertex(instance, meshes[instance.mesh], id, last_position);
  float3x3 turn = (float3x3)instance.transform;
  // Keeps normals upright under uneven scales.
  float3x3 upright = float3x3(cross(turn[1], turn[2]), cross(turn[2], turn[0]), cross(turn[0], turn[1]));
  SurfaceVertex vertex = (SurfaceVertex)0;
  vertex.position = mul(instance.transform, float4(source.position, 1));
  vertex.normal = mul(upright, source.normal);
  vertex.tangent = float4(mul(turn, source.tangent.xyz), source.tangent.w);
  vertex.uv = source.uv;
  float3 last_world = mul(instance.last_transform, float4(last_position, 1));
#ifdef SURFACE_VERTEX
  VertexPlace place;
  place.vertex = id;
  place.instance = which.instance;
  place.values = instance.values;
  place.transform = instance.transform;
  place.position = source.position;
  place.last = false;
  place.material = instance.material;
  place.mesh = instance.mesh;
  SurfaceVertex before = vertex;
  SURFACE_VERTEX(place, vertex);
  // Only the picture of the camera needs to know how things moved.
  if (!surface_pass.view) {
    before.position = last_world;
    place.transform = instance.last_transform;
    place.position = last_position;
    place.last = true;
    SURFACE_VERTEX(place, before);
    last_world = before.position;
  }
#endif
  precise float3 world = vertex.position;
  precise float4 position;
  if (surface_pass.view > cascade_count) {
    StructuredBuffer<float4x4> views = ResourceDescriptorHeap[frame.light_views];
    position = mul(views[surface_pass.view - 1 - cascade_count], float4(world, 1));
  } else if (surface_pass.view) {
    position = mul(frame.cascades[surface_pass.view - 1], float4(world, 1));
  } else {
    position = mul(frame.view_projection, float4(world, 1));
  }
  dazzle::Corner output;
  output.now = position.xyw;
  output.last = mul(frame.last_view_projection, float4(last_world, 1)).xyw;
  if (!surface_pass.view) {
    position.xy += frame.jitter * position.w;
  }
  output.position = position;
  output.world = world;
  output.normal = vertex.normal;
  output.tangent = vertex.tangent;
  output.uv = vertex.uv;
  output.material = instance.material;
  output.fade = which.fade;
#ifdef SURFACE_PIXEL
  output.instance = which.instance;
  output.values = instance.values;
#endif
#if SURFACE_CUSTOM
  output.custom = vertex.custom;
#endif
  return output;
}

// Only depth, with the holes of cutouts and of things that fade.
void CutoutPS(dazzle::Corner input, bool front : SV_IsFrontFace)
{
  using namespace dazzle;
  if (!fades_in(input)) {
    discard;
  }
  StructuredBuffer<dazzle::Material> materials = ResourceDescriptorHeap[frame.materials];
  dazzle::Material material = materials[input.material];
  if (material.flags & cutout) {
    // Shadows are too coarse for soft edges.
    bool even = !(material.flags & soft) || surface_pass.view;
    float limit = even ? material.cutoff : pixel_noise(input.position.xy) * 0.998 + 0.001;
#ifdef SURFACE_PIXEL
    clip(surface_at(point_of(input, front)).opacity - limit);
#else
    clip(material.color.a * sample_map(material.color_map, place_at(input.uv)).a - limit);
#endif
  }
}

// Depth is known by now, and the measuring must not delay its test.
[earlydepthstencil]
dazzle::Pixel SurfacePS(dazzle::Corner input, bool front : SV_IsFrontFace)
{
  using namespace dazzle;
  // Two levels may share a surface, where depth cannot tell which of them shows.
  if (!fades_in(input)) {
    discard;
  }
  // One of 16 pixels in turn is enough.
  uint2 corner = uint2(input.position.xy) & 3;
  if (frame.detail != no_index && corner.y * 4 + corner.x == (frame.step & 15)) {
    measure_detail(input.material, input.uv);
  }
  SurfacePoint at = point_of(input, front);
  dazzle::Surface surface = surface_at(at);
  StructuredBuffer<dazzle::Material> materials = ResourceDescriptorHeap[frame.materials];
  uint flags = materials[input.material].flags;
  if (!(flags & unpainted)) {
    paint_decals(surface, at);
  }
  float open = surface.occlusion;
  if (frame.occlusion != no_index) {
    Texture2D<float> occlusion = ResourceDescriptorHeap[frame.occlusion];
    open = min(open, lerp(1, occlusion.Load(int3(input.position.xy, 0)), surface.creases));
  }
  Lit lit = light_on(surface, at, open);

  dazzle::Pixel output;
#ifdef SKIN
  output.inside = 0;
  output.skin = 0;
  if (any(surface.scatter > 0)) {
    // Haze in front of it only comes once, with the rest of the light.
    float clear = (through_fog(1, -at.view, at.distance) - through_fog(0, -at.view, at.distance)).r;
    uint3 packed = uint3(sqrt(saturate(lit.inner_color)) * float3(2047, 2047, 1023) + 0.5);
    output.inside = float4(lit.inside * clear, 1);
    output.skin = uint2(input.material + 1, packed.r | packed.g << 11 | packed.b << 22);
    lit.inside = 0;
  }
#endif
  float3 light = through_fog(lit.light + lit.inner_color * lit.inside, -at.view, at.distance);
  float covers = 1;
  if (flags & blended) {
    covers = surface.opacity;
    float4 clouds = clouds_before(input.world);
    light = light * clouds.a + clouds.rgb;
  } else if (!frame.transparent && (((flags & soft) && surface.opacity < 0.9) || input.fade != 1)) {
    // Tells antialiasing that other pixels show in each picture.
    covers = 0.5;
  }
  if (frame.probe_look) {
    // The back of something solid, which a probe only sees from within.
    covers = front || (flags & (cutout | two_sided)) ? 1 : 0;
  }
  // Nothing later, such as what blends on top, can mend a pixel that is infinite or not a number.
  output.light = float4(min(max(light, 0), 65504), covers);
  output.motion = (input.now.xy / input.now.z - input.last.xy / input.last.z) * float2(0.5, -0.5);
  return output;
}
