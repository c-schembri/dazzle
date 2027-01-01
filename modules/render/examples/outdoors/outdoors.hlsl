// What the program itself adds to the renderer: land, plants, grass, water, the sky and a picture in the corner.
#if defined(LAND)
#define SURFACE_VERTEX shape_land
#define SURFACE_PIXEL paint_land
#include <dazzle/render/surface.hlsli>
#elif defined(PLANT)
#define SURFACE_VERTEX sway
#define SURFACE_PIXEL leaf
#include <dazzle/render/surface.hlsli>
#elif defined(GRASS)
#define SURFACE_VERTEX grow_blade
#define SURFACE_PIXEL blade
#include <dazzle/render/surface.hlsli>
#elif defined(WATER)
#define SURFACE_VERTEX spread_water
#define SURFACE_PIXEL water
#include <dazzle/render/surface.hlsli>
#elif defined(SKY)
#define SKY_COLOR sky_over_land
#include <dazzle/render/sky.hlsli>
#else
#include <dazzle/render/scene.hlsli>
#endif

// The same as in outdoors.cpp.
struct World {
  float3 camera;
  float time;
  float2 wind;
  // The height of a pixel that is one metre away.
  float pixel;
  float unused;
};

// The same as in outdoors.cpp, where plants need it.
float land_height(float2 p)
{
  float away = length(p);
  float height = 5 + 6 * sin(p.x * 0.011 + 1) * cos(p.y * 0.013) + 3 * sin(p.x * 0.031 + p.y * 0.017);
  height += 1.2 * sin(p.y * 0.067 - p.x * 0.041 + 2) + 0.35 * sin(p.x * 0.19 + 3) * sin(p.y * 0.17);
  height -= 14 * exp(-away * away / 7200);
  return height + 90 * smoothstep(300, 1500, away) * (0.5 + 0.5 * sin(p.x * 0.004) * cos(p.y * 0.0037));
}

float3 land_normal(float2 p)
{
  const float step = 0.25;
  float2 slope = float2(
    land_height(p + float2(step, 0)) - land_height(p - float2(step, 0)),
    land_height(p + float2(0, step)) - land_height(p - float2(0, step)));
  return normalize(float3(-slope.x, 2 * step, -slope.y));
}

float random(float2 p)
{
  return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453);
}

// Smooth hills between -1 and 1.
float noise(float2 p)
{
  float2 corner = floor(p);
  float2 part = smoothstep(0, 1, p - corner);
  return lerp(
           lerp(random(corner), random(corner + float2(1, 0)), part.x),
           lerp(random(corner + float2(0, 1)), random(corner + 1), part.x),
           part.y) *
    2 -
    1;
}

// How far the wind pushes things at some place, in metres for a plant that bends as much as grass.
float2 wind_at(World world, float2 place)
{
  float wave = sin(dot(place, float2(0.11, 0.07)) - world.time * 1.6);
  wave += 0.5 * sin(dot(place, float2(-0.23, 0.31)) - world.time * 2.7);
  return world.wind * (1 + 0.6 * wave);
}

#if defined(LAND)

// One patch has 65 by 65 vertices. values: its corner, its size, and how far from the camera its level ends.
void shape_land(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex)
{
  World world = dazzle::scene_constants<World>(place.last);
  float2 cell = float2(place.vertex % 65, place.vertex / 65);
  float size = place.values.z / 64;
  float2 flat = place.values.xy + cell * size;
  // Towards the end of a level every second vertex slides to its neighbour, until the next level takes over.
  float2 away = abs(flat - world.camera.xz);
  float end = place.values.w - 32;
  float slid = saturate((max(away.x, away.y) - end * 0.7) / (end * 0.25));
  flat -= frac(cell * 0.5) * 2 * size * slid;
  vertex.position = float3(flat.x, land_height(flat), flat.y);
  vertex.normal = float3(0, 1, 0);
  vertex.tangent = float4(1, 0, 0, 1);
  vertex.uv = flat;
}

void paint_land(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  float2 p = at.world.xz;
  surface.normal = land_normal(p);
  // Small spots would flicker where they are smaller than a pixel.
  float fine = saturate(1 - at.distance / 30);
  float spots = noise(p * 0.15) * 0.5 + noise(p * 0.7) * 0.3 * saturate(1 - at.distance / 250) + noise(p * 9) * 0.25 * fine;
  float3 grass = lerp(float3(0.045, 0.075, 0.018), float3(0.095, 0.115, 0.03), saturate(0.5 + spots));
  float3 stone = lerp(float3(0.12, 0.11, 0.10), float3(0.22, 0.2, 0.18), saturate(0.5 + spots));
  float3 sand = float3(0.26, 0.21, 0.14) * (1 + 0.2 * spots);
  surface.color = lerp(stone, grass, smoothstep(0.75, 0.88, surface.normal.y));
  surface.color = lerp(sand, surface.color, smoothstep(0.25, 0.9, at.world.y + 0.3 * spots));
  // Wet at the shore.
  surface.color *= lerp(0.5, 1, smoothstep(0, 0.25, at.world.y));
  surface.roughness = lerp(0.35, 0.95, smoothstep(0, 0.25, at.world.y));
  surface.metalness = 0;
}

#elif defined(PLANT)

// Plants are 1 high before their transform. values: how far the top bends, a phase, and two tints.
void sway(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex)
{
  World world = dazzle::scene_constants<World>(place.last);
  float2 root = float2(place.transform[0].w, place.transform[2].w);
  float2 push = wind_at(world, root) * place.values.x;
  float high = saturate(place.position.y);
  float flutter = sin(world.time * 5 + place.values.y + dot(place.position, float3(17, 11, 23)));
  vertex.position.xz += push * (high * high * (1 + 0.15 * flutter));
  vertex.position.y -= dot(push, push) * high * high * 0.3;
}

void leaf(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  surface = dazzle::standard_surface(at);
  float3 tint = float3(at.values.z, 1, at.values.w);
  surface.color *= tint;
  surface.translucency *= tint;
  // Cards of leaves stand for a round crown, whose light does not depend on the side they show.
  surface.normal = at.front ? surface.normal : -surface.normal;
}

#elif defined(GRASS)

static const float grass_range = 46;

// A tuft of blades with 7 vertices each. values: height, a random number, and lean.
void grow_blade(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex)
{
  World world = dazzle::scene_constants<World>(place.last);
  uint number = place.vertex / 7;
  uint corner = place.vertex % 7;
  float up = (corner / 2) / 3.0;
  float side = corner == 6 ? 0 : (corner % 2 ? 1 : -1);
  float2 seed = float2(place.values.y * 61 + number, place.values.y * 17);
  float turn = random(seed) * 6.2831853;
  float2 across = float2(cos(turn), sin(turn));
  float2 lean = float2(-across.y, across.x);
  float3 root = mul(place.transform, float4(0, 0, 0, 1));
  root.xz += (float2(random(seed + 3.1), random(seed + 7.7)) - 0.5) * 0.36;
  root.y = land_height(root.xz) - 0.02;
  float distance = length(root - world.camera);
  // It shrinks into the ground at the end, so that nothing appears at once.
  float height = place.values.x * (0.6 + 0.5 * random(seed + 1.3)) * saturate((grass_range - distance) / 12);
  // Never thinner than a pixel, because such blades come and go.
  float width = max(0.008, distance * world.pixel * 0.6) * (1 - 0.75 * up);
  float2 push = (wind_at(world, root.xz) * 0.35 + lean * place.values.z) * up * up * height;
  vertex.position = root + float3(push.x, height * up - dot(push, push) * 0.6, push.y);
  vertex.position.xz += across * (side * width);
  vertex.normal = normalize(float3(lean.x * 0.35, 1, lean.y * 0.35));
  vertex.tangent = float4(across.x, 0, across.y, 1);
  vertex.uv = float2(side * 0.5 + 0.5, up);
}

void blade(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  float shade = lerp(0.35, 1, at.uv.y);
  float3 color = lerp(float3(0.06, 0.11, 0.02), float3(0.16, 0.19, 0.05), at.values.y);
  surface.color = color * shade;
  surface.translucency = color * shade * 0.7;
  surface.normal = at.normal.y < 0 ? -at.normal : at.normal;
  surface.roughness = 0.65;
  surface.occlusion = shade;
}

#elif defined(WATER)

void spread_water(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex)
{
  float2 flat = float2(place.vertex & 1, place.vertex >> 1) * 2 - 1;
  vertex.position = mul(place.transform, float4(flat.x, 0, flat.y, 1));
  vertex.normal = float3(0, 1, 0);
  vertex.tangent = float4(1, 0, 0, 1);
  vertex.uv = flat;
}

void water(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  World world = dazzle::scene_constants<World>();
  // Waves that are smaller than a pixel only make the water rougher.
  float pixel = world.pixel * at.distance / max(at.view.y, 0.05);
  float2 slope = 0;
  float lost = 0;
  for (uint i = 0; i < 9; ++i) {
    float angle = i * 2.399963;
    float wave_length = 3.1 * pow(0.72, i);
    float2 way = float2(cos(angle), sin(angle)) / wave_length * 6.2831853;
    float steep = 0.028;
    float shown = saturate(wave_length / (pixel * 4) - 0.5);
    slope += way / length(way) * cos(dot(at.world.xz, way) + world.time * sqrt(9.81 * length(way))) * steep * shown;
    lost += steep * steep * (1 - shown);
  }
  surface.normal = normalize(float3(-slope.x, 1, -slope.y));
  surface.roughness = clamp(sqrt(0.0025 + sqrt(lost * 0.5) * 0.35), 0.05, 0.4);
  surface.metalness = 0;
  surface.color = 0;
  surface.opacity = 1;

  float stretch = at.distance / at.depth;
  float deep = max(dazzle::depth_behind(at.pixel) - at.depth, 0) * stretch;
  float2 shift = mul((float3x3)dazzle::frame.view, float3(slope.x, 0, slope.y)).xy * float2(1, -1);
  float2 moved = at.pixel + shift * (saturate(deep) * 0.35 / (world.pixel * at.distance));
  // What stands in front of the water must not show up in it.
  float behind = (dazzle::depth_behind(moved) - at.depth) * stretch;
  if (behind <= 0) {
    moved = at.pixel;
    behind = deep;
  }
  float3 through = exp(-behind * float3(0.55, 0.16, 0.12));
  float mirrored = 0.02 + 0.98 * pow(1 - saturate(dot(at.view, surface.normal)), 5);
  float3 body = float3(0.01, 0.035, 0.035) * dazzle::sky_light(float3(0, 1, 0));
  surface.emission = (dazzle::light_behind(moved) * through + body * (1 - through)) * (1 - mirrored);
}

#elif defined(SKY)

float3 sky_over_land(float3 direction, bool seen)
{
  float3 sun = dazzle::frame.sun_direction;
  float day = smoothstep(-0.1, 0.35, sun.y);
  float low = 1 - smoothstep(0.05, 0.5, sun.y);
  float up = max(direction.y, 0);
  float3 zenith = lerp(float3(0.01, 0.015, 0.04), float3(0.10, 0.24, 0.62), day);
  float3 horizon = lerp(float3(0.03, 0.03, 0.05), lerp(float3(0.55, 0.68, 0.85), float3(0.85, 0.5, 0.28), low), day);
  float3 color = lerp(horizon, zenith, 1 - pow(1 - up, 3));
  float near_sun = saturate(dot(direction, sun));
  color += dazzle::frame.sun_color * (0.04 * pow(near_sun, 12) + 0.08 * pow(near_sun, 120));
  if (seen) {
    color += dazzle::frame.sun_color * 40 * smoothstep(0.99993, 0.99997, near_sun);
  }
  return lerp(color, float3(0.06, 0.07, 0.04) * day, smoothstep(0, 0.08, -direction.y));
}

#elif defined(PLACE)

struct Constants {
  uint target;
  uint count;
  uint model;
  uint limit;
};

ConstantBuffer<Constants> constants : register(b0);
ConstantBuffer<World> world : register(b2);

// A tuft for every quarter of a metre around the camera, always at the same places.
[numthreads(8, 8, 1)]
void PlaceCS(uint2 id : SV_DispatchThreadID)
{
  const float spacing = 0.25;
  int2 cell = int2(floor(world.camera.xz / spacing)) + int2(id) - 192;
  float number = random(float2(cell) * 0.37);
  float2 p = (float2(cell) + float2(random(float2(cell) + 0.5), random(float2(cell) + 9.5))) * spacing;
  float height = land_height(p);
  if (length(float3(p.x, height, p.y) - world.camera) > 46 || height < 0.7 + number * 0.5 || land_normal(p).y < 0.8) {
    return;
  }
  RWStructuredBuffer<uint> count = ResourceDescriptorHeap[constants.count];
  uint place;
  InterlockedAdd(count[0], 1, place);
  if (place >= constants.limit) {
    return;
  }
  dazzle::SetInstance tuft;
  tuft.transform = float3x4(1, 0, 0, p.x, 0, 1, 0, height, 0, 0, 1, p.y);
  tuft.values = float4(0.22 + 0.25 * saturate(0.5 + 0.5 * noise(p * 0.3)), number, 0.3 + 0.5 * number, 0);
  tuft.model = constants.model;
  RWStructuredBuffer<dazzle::SetInstance> target = ResourceDescriptorHeap[constants.target];
  target[place] = tuft;
}

#else

struct Constants {
  float4 place;
  uint picture;
};

ConstantBuffer<Constants> constants : register(b0);

struct Corner {
  float4 position : SV_Position;
  float2 uv : UV;
};

Corner PanelVS(uint id : SV_VertexID)
{
  Corner output;
  output.uv = float2(id == 1 || id == 4 || id == 5, id == 2 || id == 3 || id == 5);
  output.position = float4(lerp(constants.place.xy, constants.place.zw, output.uv) * float2(2, -2) + float2(-1, 1), 0, 1);
  return output;
}

// The portrait over a dark panel.
float4 PanelPS(Corner input) : SV_Target
{
  Texture2D<float4> picture = ResourceDescriptorHeap[constants.picture];
  float4 color = picture.SampleLevel(linear_clamp, input.uv, 0);
  float alpha = color.a + 0.55 * (1 - color.a);
  return float4(lerp(float3(0.02, 0.025, 0.035), color.rgb, color.a / alpha), alpha);
}

#endif
