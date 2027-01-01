#pragma once
// Following rays through the scene, for shaders on devices with inline ray tracing.
#include <dazzle/render/scene.hlsli>

namespace dazzle {

uint scramble(uint value)
{
  uint state = value * 747796405 + 2891336453;
  uint word = ((state >> ((state >> 28) + 4)) ^ state) * 277803737;
  return (word >> 22) ^ word;
}

float next_random(inout uint seed)
{
  seed = scramble(seed);
  return (seed >> 8) / 16777216.0;
}

// A random direction away from a surface, more often straight than flat.
float3 scatter(float3 normal, inout uint seed)
{
  float angle = next_random(seed) * 2 * pi;
  float around = next_random(seed);
  float3 side = normalize(cross(abs(normal.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0), normal));
  return side * cos(angle) * sqrt(around) + cross(normal, side) * sin(angle) * sqrt(around) + normal * sqrt(1 - around);
}

float3 to_last(float3 world)
{
  float4 last = mul(frame.last_view_projection, float4(world, 1));
  return float3(last.xy / last.w * float2(0.5, -0.5) + 0.5, last.w);
}

float2 texture_place(Mesh mesh, uint triangle_index, float2 b)
{
  StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[frame.vertices];
  StructuredBuffer<uint> indices = ResourceDescriptorHeap[frame.indices];
  uint first = mesh.first_index[0] + triangle_index * 3;
  return vertices[mesh.first_vertex + indices[first]].uv * (1 - b.x - b.y) +
    vertices[mesh.first_vertex + indices[first + 1]].uv * b.x +
    vertices[mesh.first_vertex + indices[first + 2]].uv * b.y;
}

// Whether a ray goes through a hole in a cutout.
bool is_hole(uint instance_index, uint triangle_index, float2 b)
{
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Instance instance = instances[instance_index];
  Material material = materials[instance.material];
  float alpha = material.color.a;
  if (material.color_map != no_index) {
    Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(material.color_map)];
    alpha *= map.SampleLevel(linear_repeat, texture_place(meshes[instance.mesh], triangle_index, b), 0).a;
  }
  return alpha < material.cutoff;
}

// Which instances a ray can hit: those that hide what is behind them, or also those that are see-through.
static const uint solid_mask = 1;
static const uint every_mask = 3;

bool blocked(float3 from, float3 direction, float distance)
{
  RaytracingAccelerationStructure scene = ResourceDescriptorHeap[frame.ray_scene];
  RayDesc ray = {from, 0, direction, distance};
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  // What is see-through casts no shadow.
  query.TraceRayInline(scene, RAY_FLAG_NONE, solid_mask, ray);
  // Only cutouts ask.
  while (query.Proceed()) {
    if (!is_hole(query.CandidateInstanceID(), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics())) {
      query.CommitNonOpaqueTriangleHit();
    }
  }
  return query.CommittedStatus() != COMMITTED_NOTHING;
}

// Light of one source without its shadow, as a part of what a white surface sends on. Also gives the way there.
float3 light_of(Light source, float3 position, float3 normal, out float3 way, out float distance)
{
  float3 apart = source.position - position;
  float square = max(dot(apart, apart), 1e-4);
  distance = sqrt(square);
  way = apart / distance;
  float window = saturate(1 - pow(square / (source.range * source.range), 2));
  float cone = saturate((dot(-way, source.direction) - source.cos_outer) / (source.cos_inner - source.cos_outer));
  return source.color * (window * window * cone * cone / square * saturate(dot(normal, way)) / pi);
}

// Light of all sources together. Looks at no more than this many, and follows one ray to see what is in shadow.
float3 light_of_all(float3 position, float3 normal, uint most, inout uint seed)
{
  StructuredBuffer<Light> lights = ResourceDescriptorHeap[frame.lights];
  uint count = min(frame.light_count, most);
  float3 sum = 0;
  float weights = 0;
  float3 chosen_way = 0;
  float chosen_distance = 0;
  for (uint i = 0; i < count; ++i) {
    uint index = frame.light_count <= most ? i : min(uint(next_random(seed) * frame.light_count), frame.light_count - 1);
    float3 way;
    float distance;
    float3 light = light_of(lights[index], position, normal, way, distance);
    float weight = max(light.r, max(light.g, light.b));
    sum += light;
    weights += weight;
    // The brighter a light, the more likely its shadow stands for those of all.
    if (weight > 0 && next_random(seed) * weights <= weight) {
      chosen_way = way;
      chosen_distance = distance;
    }
  }
  if (weights <= 0 || blocked(position, chosen_way, chosen_distance * 0.999)) {
    return 0;
  }
  return sum * (float(frame.light_count) / count);
}

// Light that one surface sends on evenly. Mirrors need it sharper than light that spreads anyway. The last picture can
// only remember what is solid.
float3 light_from(
  float3 position,
  float3 normal,
  float distance,
  float2 uv,
  uint material_index,
  bool sharp,
  bool solid,
  inout uint seed)
{
  // If the last picture shows the place, it already knows all light there, even what bounced more often.
  float3 last = to_last(position);
  if (solid && frame.last_light != no_index && frame.last_guide != no_index && last.z > 0 && all(last.xy > 0.01) && all(last.xy < 0.99)) {
    Texture2D<float4> guides = ResourceDescriptorHeap[frame.last_guide];
    float4 guide = guides.SampleLevel(nearest_clamp, last.xy, 0);
    if (abs(guide.w - last.z) < 0.03 * last.z && dot(guide.xyz, normal) > 0.7) {
      Texture2D<float4> light = ResourceDescriptorHeap[frame.last_light];
      return light.SampleLevel(linear_clamp, last.xy, 0).rgb;
    }
  }
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Material material = materials[material_index];
  float3 color = material.color.rgb;
  float3 light = material.emission;
  // Far away only the average of a texture counts.
  float level = (sharp ? 0 : 3) + log2(1 + distance);
  if (material.color_map != no_index) {
    Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(material.color_map)];
    color *= map.SampleLevel(linear_repeat, uv, level).rgb;
  }
  if (material.emission_map != no_index) {
    Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(material.emission_map)];
    light *= map.SampleLevel(linear_repeat, uv, level).rgb;
  }
  float3 start = position + normal * (0.001 * distance + 0.005);
  float facing = dot(normal, frame.sun_direction);
  if (facing > 0 && any(frame.sun_color > 0) && !blocked(start, frame.sun_direction, 1e4)) {
    light += color / pi * facing * frame.sun_color * cloud_light(start);
  }
  if (frame.light_count) {
    light += color * light_of_all(start, normal, sharp ? 16 : 1, seed);
  }
  if (sharp && !blocked(start, scatter(normal, seed), 1e4)) {
    light += color * sky_light(normal);
  }
  return light;
}

struct Hit {
  uint instance;
  uint triangle_index;
  float2 place;
  float distance;
};

// Light from where a ray hit something, and in alpha how much that hides of what is behind it.
float4 light_from_hit(float3 from, float3 direction, Hit hit, bool sharp, bool solid, inout uint seed)
{
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[frame.vertices];
  StructuredBuffer<uint> indices = ResourceDescriptorHeap[frame.indices];
  Instance instance = instances[hit.instance];
  Mesh mesh = meshes[instance.mesh];
  float2 uv = texture_place(mesh, hit.triangle_index, hit.place);
  float alpha = 1;
  if (!solid) {
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
    Material material = materials[instance.material];
    alpha = material.color.a;
    if (material.color_map != no_index) {
      Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(material.color_map)];
      alpha *= map.SampleLevel(linear_repeat, uv, (sharp ? 0 : 3) + log2(1 + hit.distance)).a;
    }
    alpha = saturate(alpha);
    if (alpha < 0.005) {
      return 0;
    }
  }
  uint first = mesh.first_index[0] + hit.triangle_index * 3;
  float3 parts = float3(1 - hit.place.x - hit.place.y, hit.place);
  float3 normal = 0;
  for (uint i = 0; i < 3; ++i) {
    uint id = indices[first + i];
    if (instance.posed != no_index) {
      StructuredBuffer<PosedVertex> posed = ResourceDescriptorHeap[NonUniformResourceIndex(instance.posed)];
      normal += posed[id].normal * parts[i];
    } else {
      normal += vertices[mesh.first_vertex + id].normal * parts[i];
    }
  }
  normal = normalize(mul((float3x3)instance.transform, normal));
  normal *= dot(normal, direction) > 0 ? -1 : 1;
  float3 position = from + direction * hit.distance;
  return float4(light_from(position, normal, hit.distance, uv, instance.material, sharp, solid, seed), alpha);
}

// More see-through things than this in a row, and the farthest ones are left out.
static const uint layer_limit = 4;

// What light comes from a direction. Alpha is zero if nothing but the sky is there.
float4 trace_scene(float3 from, float3 direction, bool sharp, inout uint seed)
{
  RaytracingAccelerationStructure scene = ResourceDescriptorHeap[frame.ray_scene];
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  RayDesc ray = {from, 0, direction, 1e4};
  // Rays find see-through things in any order. Keep the nearest of them, from near to far.
  Hit layers[layer_limit];
  uint count = 0;
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, every_mask, ray);
  while (query.Proceed()) {
    Hit hit = {
      query.CandidateInstanceID(),
      query.CandidatePrimitiveIndex(),
      query.CandidateTriangleBarycentrics(),
      query.CandidateTriangleRayT(),
    };
    uint flags = materials[instances[hit.instance].material].flags;
    if (!(flags & blended)) {
      if (!is_hole(hit.instance, hit.triangle_index, hit.place)) {
        query.CommitNonOpaqueTriangleHit();
      }
      continue;
    }
    bool shows = (flags & two_sided) || query.CandidateTriangleFrontFace();
    for (uint i = 0; i < count; ++i) {
      // A ray may find the same triangle twice.
      shows = shows && (layers[i].instance != hit.instance || layers[i].triangle_index != hit.triangle_index);
    }
    if (!shows || (count == layer_limit && layers[layer_limit - 1].distance <= hit.distance)) {
      continue;
    }
    uint place = min(count, layer_limit - 1);
    for (; place > 0 && layers[place - 1].distance > hit.distance; --place) {
      layers[place] = layers[place - 1];
    }
    layers[place] = hit;
    count = min(count + 1, layer_limit);
  }
  float4 light = float4(sky_color(direction), 0);
  float end = 1e5;
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    Hit hit = {
      query.CommittedInstanceID(),
      query.CommittedPrimitiveIndex(),
      query.CommittedTriangleBarycentrics(),
      query.CommittedRayT(),
    };
    end = hit.distance;
    light = float4(light_from_hit(from, direction, hit, sharp, true, seed).rgb, 1);
  }
  while (count > 0) {
    Hit layer = layers[--count];
    if (layer.distance < end) {
      float4 over = light_from_hit(from, direction, layer, sharp, false, seed);
      light = float4(lerp(light.rgb, over.rgb, over.a), max(light.a, over.a > 0));
    }
  }
  return light;
}

} // namespace dazzle
