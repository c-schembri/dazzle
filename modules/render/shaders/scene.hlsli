#pragma once
// The layouts of src/layout.hpp.
#include <dazzle/bindings.hlsli>

static const uint cascade_count = 4;
static const uint3 cluster_grid = uint3(16, 9, 24);
static const uint light_words = 32;
static const uint decal_words = 8;
static const uint cluster_words = light_words + decal_words;
static const float pi = 3.14159265;

struct FrameData {
  float4x4 view_projection;
  float4x4 view;
  float4x4 cascades[cascade_count];
  float4 cascade_texels;
  float4 cascade_ends;
  float3 camera;
  float exposure;
  float3 sun_direction;
  uint shadows;
  float3 sun_color;
  uint shadow_map;
  float3 zenith;
  uint encode_srgb;
  float3 horizon;
  uint light_count;
  float3 ground;
  uint clusters;
  float2 projection;
  float2 size;
  uint instances;
  uint meshes;
  uint materials;
  uint lights;
  uint vertices;
  float cluster_near;
  float cluster_far;
  float near_distance;
  float4x4 last_view_projection;
  // Shifts the picture by less than a pixel, differently in each frame.
  float2 jitter;
  // Counts the frames of a Renderer.
  uint step;
  // Textures and a buffer, or no_index.
  uint occlusion;
  uint auto_exposure;
  float bloom;
  // Matrices of the shadows of lights, and their maps.
  uint light_views;
  uint light_shadow_map;
  float3 fog_color;
  float fog_density;
  float fog_falloff;
  float fog_sun;
  // Vertices that only some meshes have, and what moves them.
  uint skins;
  uint morphs;
  uint joints;
  uint morph_weights;
  // A ColorSpace: 0 for SDR, 1 for HDR10 and 2 for linear HDR.
  uint hdr;
  float paper_nits;
  float maximum_nits;
  uint decals;
  uint decal_count;
  // Makes textures as sharp as the finished picture, whose size is below.
  float mip_bias;
  float2 output_size;
  // A cube that gets blurrier with each level, or no_index.
  uint environment;
  float environment_levels;
  // Cosine and sine.
  float2 environment_turn;
  float environment_strength;
  // The last picture before tone mapping, or no_index.
  uint last_light;
  uint scene_depth;
  // Light that bounced, with its guide, and the indices of all triangles.
  uint bounced;
  uint bounce_guide;
  uint indices;
  // What rays hit, and the guide of the last picture, or no_index.
  uint ray_scene;
  uint last_guide;
  // Whether surfaces mirror the last picture.
  uint mirrors;
  // Clouds in front of each place near the camera, for what is see-through: cloud_slices pictures, or no_index.
  uint clouds;
  // Takes what each material needs of its textures, or no_index.
  uint detail;
  // How much sun gets through the clouds: a picture of the plane at their lower side, or no_index. Its four channels are
  // for places there and one, two and three quarters up.
  uint cloud_shadow;
  float2 cloud_center;
  float cloud_reach;
  float cloud_bottom;
  float cloud_darkness;
  float cloud_top;
  float4 environment_waves[9];
};

ConstantBuffer<FrameData> frame : register(b1);

struct Instance {
  row_major float3x4 transform;
  row_major float3x4 last_transform;
  uint mesh;
  uint material;
  // Around everything that the mesh can reach right now, before the transform.
  float3 center;
  float radius;
  // Places in the buffers of this frame, or no_index.
  uint joints;
  uint last_joints;
  uint morph_weights;
  uint morph_count;
  // A buffer with its vertices for rays, or no_index if they are those of the mesh.
  uint posed;
};

struct Mesh {
  uint first_vertex;
  uint level_count;
  uint first_index[8];
  uint index_count[8];
  float error[8];
  uint first_skin;
  uint first_morph;
  uint vertex_count;
  uint first_meshlet[8];
  // None for levels that are drawn whole.
  uint meshlet_count[8];
};

struct SkinVertex {
  uint joints[2];
  float4 weights;
};

struct MorphVertex {
  float3 position;
  float3 normal;
};

struct PosedVertex {
  float3 position;
  float3 normal;
};

static const uint cutout = 1;
static const uint two_sided = 2;
static const uint blended = 4;

struct Material {
  float4 color;
  float3 emission;
  float roughness;
  float metalness;
  float cutoff;
  uint color_map;
  uint surface_map;
  uint normal_map;
  uint emission_map;
  uint flags;
  uint height_map;
  float height;
  float coat;
  float coat_roughness;
  float3 sheen;
  float sheen_roughness;
  // How far each colour spreads under the surface. Zero means not at all.
  float3 scatter;
};

struct Light {
  float3 position;
  float range;
  float3 color;
  float cos_outer;
  float3 direction;
  float cos_inner;
  // The first of one or six shadow maps, or no_index.
  uint shadow;
  uint point_light;
};

struct Vertex {
  float3 position;
  float3 normal;
  float4 tangent;
  float2 uv;
};

struct Decal {
  // From the world into a box from -1 to 1.
  row_major float3x4 inverse;
  float4 color;
  float3 center;
  float radius;
  // Where its picture falls from.
  float3 from;
  uint color_map;
  float roughness;
  float metalness;
};

// The edge in front of a slice of light clusters, as a distance along the view.
float cluster_edge(uint slice)
{
  if (slice == 0) {
    return 0;
  }
  if (slice >= cluster_grid.z) {
    return 1e7;
  }
  return frame.cluster_near * pow(frame.cluster_far / frame.cluster_near, float(slice) / cluster_grid.z);
}

uint cluster_slice(float depth)
{
  float place = log(depth / frame.cluster_near) / log(frame.cluster_far / frame.cluster_near);
  return uint(clamp(place * cluster_grid.z, 0, cluster_grid.z - 1));
}

// Light that reaches the camera from a place this far away, through the haze between them.
float3 through_fog(float3 light, float3 direction, float distance)
{
  if (frame.fog_density <= 0) {
    return light;
  }
  // The haze along the way, added up exactly.
  float rise = direction.y * frame.fog_falloff;
  float amount = frame.fog_density * exp(-max(frame.camera.y, -1e3) * frame.fog_falloff);
  float turns = rise * distance;
  float way = abs(turns) < 1e-3 ? distance : (1 - exp(-clamp(turns, -60, 60))) / rise;
  float left = exp(-min(amount * way, 60));
  float ahead = saturate(dot(direction, frame.sun_direction));
  float3 haze = frame.fog_color + frame.sun_color * frame.fog_sun * pow(ahead, 8);
  return lerp(haze, light, left);
}

// Between the heights that a texel of the shadows of clouds knows, and full sun above them.
float light_at_height(float4 levels, float height)
{
  float place = saturate(height) * 4;
  uint first = min(uint(place), 3);
  return lerp(levels[first], first == 3 ? 1 : levels[first + 1], place - first);
}

// The part of the light of the sun that clouds let through to a place.
float cloud_light(float3 world)
{
  float height = (world.y - frame.cloud_bottom) / (frame.cloud_top - frame.cloud_bottom);
  if (frame.cloud_shadow == no_index || height >= 1) {
    return 1;
  }
  Texture2D<float4> map = ResourceDescriptorHeap[frame.cloud_shadow];
  float2 shift = frame.sun_direction.xz / max(frame.sun_direction.y, 0.05);
  float2 place = world.xz + shift * (frame.cloud_bottom - world.y) - frame.cloud_center;
  float4 levels = map.SampleLevel(linear_clamp, place / frame.cloud_reach * 0.5 + 0.5, 0);
  float edge = max(abs(place.x), abs(place.y)) / frame.cloud_reach;
  if (edge > 0.5) {
    // Nobody can tell single clouds so far away, so their average does.
    float4 mean = 0;
    for (uint i = 0; i < 64; ++i) {
      mean += map.SampleLevel(linear_clamp, (float2(i % 8, i / 8) + 0.5) / 8, 0) / 64;
    }
    levels = lerp(levels, mean, smoothstep(0.5, 1, edge));
  }
  return lerp(1, light_at_height(levels, height), frame.cloud_darkness);
}

static const uint cloud_slices = 64;
static const float cloud_slice_near = 200;
static const float cloud_slice_far = 20000;

// The distance that a part of all slices reaches, and back.
float slice_distance(float part)
{
  return cloud_slice_near * (exp(part * log(1 + cloud_slice_far / cloud_slice_near)) - 1);
}

float slice_part(float distance)
{
  return log(1 + distance / cloud_slice_near) / log(1 + cloud_slice_far / cloud_slice_near);
}

// The light of the clouds between the camera and a place, and in alpha the part that they leave of what is there.
float4 clouds_before(float3 world)
{
  const float4 nothing = float4(0, 0, 0, 1);
  if (frame.clouds == no_index) {
    return nothing;
  }
  Texture3D<float4> volume = ResourceDescriptorHeap[frame.clouds];
  float4 clip = mul(frame.view_projection, float4(world, 1));
  float part = slice_part(length(world - frame.camera));
  float2 uv = clip.xy / max(clip.w, 1e-4) * float2(0.5, -0.5) + 0.5;
  float4 clouds = volume.SampleLevel(linear_clamp, float3(uv, part), 0);
  return lerp(nothing, clouds, saturate(part * cloud_slices * 2));
}

float3 turn_environment(float3 direction)
{
  float2 turn = frame.environment_turn;
  return float3(
    direction.x * turn.x - direction.z * turn.y,
    direction.y,
    direction.x * turn.y + direction.z * turn.x);
}

float3 environment_color(float3 direction, float roughness)
{
  TextureCube<float4> environment = ResourceDescriptorHeap[frame.environment];
  float level = roughness * (frame.environment_levels - 1);
  return environment.SampleLevel(linear_clamp, turn_environment(direction), level).rgb * frame.environment_strength;
}

// All light from the sky on a surface that faces this way.
float3 sky_light(float3 normal)
{
  if (frame.environment == no_index) {
    return lerp(frame.ground, lerp(frame.horizon, frame.zenith, 0.5), normal.y * 0.5 + 0.5);
  }
  float3 n = turn_environment(normal);
  float4 light = frame.environment_waves[0];
  light += frame.environment_waves[1] * n.y + frame.environment_waves[2] * n.z + frame.environment_waves[3] * n.x;
  light += frame.environment_waves[4] * n.x * n.y + frame.environment_waves[5] * n.y * n.z;
  light += frame.environment_waves[6] * (3 * n.y * n.y - 1) + frame.environment_waves[7] * n.x * n.z;
  light += frame.environment_waves[8] * (n.x * n.x - n.z * n.z);
  return max(light.rgb, 0) * frame.environment_strength;
}

float3 sky_color(float3 direction)
{
  if (frame.environment != no_index) {
    return environment_color(direction, 0);
  }
  float up = direction.y;
  float3 above = lerp(frame.horizon, frame.zenith, sqrt(saturate(up)));
  return lerp(above, frame.ground, smoothstep(0, 0.05, -up));
}

// Where a pixel is in front of the camera, with y up and z backwards.
float3 view_position(Texture2D<float> depths, float2 uv)
{
  float distance = frame.near_distance / max(depths.SampleLevel(nearest_clamp, uv, 0), 1e-7);
  return float3((uv * float2(2, -2) + float2(-1, 1) - frame.jitter) / frame.projection * distance, -distance);
}

float3 view_normal(Texture2D<float> depths, float2 uv, float3 center)
{
  float2 pixel = 1 / frame.size;
  // The nearer neighbour on each axis, so edges do not bend the normal.
  float3 right = view_position(depths, uv + float2(pixel.x, 0)) - center;
  float3 left = center - view_position(depths, uv - float2(pixel.x, 0));
  float3 up = view_position(depths, uv - float2(0, pixel.y)) - center;
  float3 down = center - view_position(depths, uv + float2(0, pixel.y));
  // There is nothing beyond the border of the picture.
  bool2 first = uv < pixel;
  bool2 last = uv > 1 - pixel;
  bool use_right = first.x || (!last.x && abs(right.z) < abs(left.z));
  bool use_up = last.y || (!first.y && abs(up.z) < abs(down.z));
  return normalize(cross(use_right ? right : left, use_up ? up : down));
}

float3 view_to_world(float3 position)
{
  return mul(transpose((float3x3)frame.view), position) + frame.camera;
}
