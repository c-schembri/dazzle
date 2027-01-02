#pragma once
// What the renderer knows about a scene, in register b1. The layouts are those of src/layout.hpp and may change with any
// version of Dazzle. Programs had better use the functions here and in surface.hlsli than the members of frame.
#include <dazzle/bindings.hlsli>

namespace dazzle {

static const uint cascade_count = 4;
static const uint3 cluster_grid = uint3(16, 9, 24);
static const uint light_words = 32;
static const uint decal_words = 32;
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
  // A ColorSpace: 0 for SDR, 1 for HDR10 and 2 for linear HDR. 3 leaves light as it is.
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
  // What the program gave as Scene::constants, now and for the last picture, and as MaterialDesc::constants, or no_index.
  uint program;
  uint last_program;
  uint program_materials;
  // What the program gave as MeshDesc::extra.
  uint extras;
  // Instance sets, and the parts of all models that they show, or no_index.
  uint sets;
  uint parts;
  // Whether alpha says how much of each pixel things cover, and nothing shows behind them.
  uint transparent;
  // A buffer that takes the place of environment_waves, or no_index.
  uint sky_waves;
  // How much of the colour of the haze comes from the sky.
  float fog_sky;
  // Copies of light and depth without what is see-through, or no_index.
  uint solid_light;
  uint solid_depth;
  // Metres that contact shadows of the sun reach, or zero for none.
  float contact;
  float fog_sides;
  float fog_lamps;
  // The mean light of haze up to each place near the camera: a block of fog_grid texels, or no_index.
  uint fog_volume;
  float fog_reach;
  // Boxes of light probes, or no_index.
  uint probes;
  uint probe_count;
  // Whether a probe is looking, which must not take the light of the sky for that of probes that know nothing yet.
  uint probe_look;
  uint unused;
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
  // Instance::values.
  float4 values;
  // Whether it has a pose, or was elsewhere in the last picture.
  uint moves;
};

// One thing in an instance set, as SetInstance in C++. A compute shader of the program may write these.
struct SetInstance {
  row_major float3x4 transform;
  // For surface shaders.
  float4 values;
  // Model::index, or no_index for nothing at all.
  uint model;
};

struct InstanceSet {
  // A buffer of SetInstance, and one whose number at a place says how many there are, or no_index for all.
  uint instances;
  uint counts;
  uint count_place;
  uint limit;
  // Where its groups of 64 begin among those of all sets.
  uint first_group;
};

// One level of one mesh of a model.
struct Part {
  uint mesh;
  uint material;
  // It shows between these distances, for a thing of scale 1, and takes this part of them to appear and to go.
  float near;
  float far;
  float fade;
  // Places in the draws of each view: whole, and while fading.
  uint draw;
  uint fading_draw;
  uint shadows;
};

// What each draw reads from its vertex buffer about the thing it draws. Without a set, the first number is that of an
// Instance.
struct Which {
  uint instance;
  uint set;
  uint part;
  // Above zero: the part of its pixels that show. Below zero: the part that does not.
  float fade;
};

struct Mesh {
  // Or no_index if the program makes the vertices.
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
  // Bytes in the buffer of extra data, and for each vertex.
  uint first_extra;
  uint extra_stride;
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
// Alpha is the part of the pixels that show. The next one scatters light like strands of hair.
static const uint soft = 8;
static const uint hair = 16;
// Decals leave it alone.
static const uint unpainted = 32;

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
  // The list of draws it belongs to: three for each surface shader, one-sided, two-sided, and one-sided while fading.
  uint bucket;
  // Where its MaterialDesc::constants begin, in bytes.
  uint constants;
  // Metres that its vertex function moves vertices at most.
  float reach;
  // The part of the light from behind that comes through, as a factor on its colour.
  float3 translucency;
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
  uint normal_map;
  uint emission_map;
  float3 emission;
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
  float4 waves[9] = frame.environment_waves;
  if (frame.sky_waves != no_index) {
    StructuredBuffer<float4> made = ResourceDescriptorHeap[frame.sky_waves];
    for (uint i = 0; i < 9; ++i) {
      waves[i] = made[i];
    }
  }
  float4 light = waves[0];
  light += waves[1] * n.y + waves[2] * n.z + waves[3] * n.x;
  light += waves[4] * n.x * n.y + waves[5] * n.y * n.z;
  light += waves[6] * (3 * n.y * n.y - 1) + waves[7] * n.x * n.z;
  light += waves[8] * (n.x * n.x - n.z * n.z);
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

static const uint3 fog_grid = uint3(160, 90, 64);

// The distance that a part of the block of haze reaches, and back. Steps are finest at the camera.
float fog_distance(float part)
{
  return frame.fog_reach / 16 * (exp(part * log(17)) - 1);
}

float fog_part(float distance)
{
  return log(1 + distance * 16 / frame.fog_reach) / log(17);
}

// The part of the light that haze leaves along a way from the camera, added up exactly.
float left_by_fog(float3 direction, float distance)
{
  float rise = direction.y * frame.fog_falloff;
  float amount = frame.fog_density * exp(-max(frame.camera.y, -1e3) * frame.fog_falloff);
  float turns = rise * distance;
  float way = abs(turns) < 1e-3 ? distance : (1 - exp(-clamp(turns, -60, 60))) / rise;
  return exp(-min(amount * way, 60));
}

// Light that haze sends to the camera wherever it is, and what it adds where the sun shines.
float3 haze_around(float3 direction)
{
  float3 color = frame.fog_color;
  if (frame.fog_sky > 0) {
    // As the sky above the horizon there, without anything small in it.
    float3 flat = normalize(float3(direction.x, max(direction.y, 0.05), direction.z));
    float3 sky = frame.environment == no_index ? sky_color(flat) : environment_color(flat, 0.5);
    color = lerp(color, sky, frame.fog_sky);
  }
  return color;
}

float3 sun_in_haze(float3 direction)
{
  float ahead = saturate(dot(direction, frame.sun_direction));
  return frame.sun_color * (frame.fog_sun * pow(ahead, 8) + frame.fog_sides);
}

// Light that reaches the camera from a place this far away, through the haze between them.
float3 through_fog(float3 light, float3 direction, float distance)
{
  if (frame.fog_density <= 0) {
    return light;
  }
  float left = left_by_fog(direction, distance);
  float3 haze = haze_around(direction) + sun_in_haze(direction);
  if (frame.fog_volume != no_index) {
    Texture3D<float4> volume = ResourceDescriptorHeap[frame.fog_volume];
    float3 clip = mul(frame.view_projection, float4(direction, 0)).xyw;
    float2 uv = clip.xy / max(clip.z, 1e-4) * float2(0.5, -0.5) + 0.5;
    float3 near = volume.SampleLevel(linear_clamp, float3(uv, min(fog_part(distance), 1)), 0).rgb;
    // Nobody looked for shadows beyond its end.
    float left_there = distance > frame.fog_reach ? left_by_fog(direction, frame.fog_reach) : left;
    haze = lerp(near, haze, (left_there - left) / max(1 - left, 1e-6));
  }
  return lerp(haze, light, left);
}

// Where a pixel is in front of the camera, with y up and z backwards.
float3 view_position(float depth, float2 uv)
{
  float distance = frame.near_distance / max(depth, 1e-7);
  return float3((uv * float2(2, -2) + float2(-1, 1) - frame.jitter) / frame.projection * distance, -distance);
}

float3 view_position(Texture2D<float> depths, float2 uv)
{
  return view_position(depths.SampleLevel(nearest_clamp, uv, 0), uv);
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

// What a draw is about, whether it comes from an instance set or not.
Instance instance_of(Which which)
{
  if (which.set == no_index) {
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
    return instances[which.instance];
  }
  StructuredBuffer<InstanceSet> sets = ResourceDescriptorHeap[frame.sets];
  StructuredBuffer<Part> parts = ResourceDescriptorHeap[frame.parts];
  StructuredBuffer<SetInstance> all = ResourceDescriptorHeap[NonUniformResourceIndex(sets[which.set].instances)];
  SetInstance source = all[which.instance];
  Instance instance = (Instance)0;
  instance.transform = source.transform;
  instance.last_transform = source.transform;
  instance.mesh = parts[which.part].mesh;
  instance.material = parts[which.part].material;
  instance.joints = no_index;
  instance.last_joints = no_index;
  instance.morph_weights = no_index;
  instance.posed = no_index;
  instance.values = source.values;
  return instance;
}

// A number from 0 to 1 for each pixel, spread so evenly that few neighbours and few pictures in a row make a good
// average.
float pixel_noise(float2 pixel)
{
  // Without antialiasing nothing blends the pictures, so they had better all be the same.
  float turn = any(frame.jitter) ? 5.588238 * (frame.step % 64) : 0;
  return frac(52.9829189 * frac(dot(floor(pixel) + turn, float2(0.06711056, 0.00583715))));
}

// Scene::constants, as the type that the program uses for them, without the padding of constant buffers. Those of the
// last picture are for finding out how far things moved.
template <typename T>
T scene_constants(bool last = false)
{
  ByteAddressBuffer all = ResourceDescriptorHeap[last ? frame.last_program : frame.program];
  return all.Load<T>(0);
}

// MaterialDesc::constants of a material.
template <typename T>
T material_constants(uint material)
{
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  ByteAddressBuffer all = ResourceDescriptorHeap[frame.program_materials];
  return all.Load<T>(materials[material].constants);
}

} // namespace dazzle
