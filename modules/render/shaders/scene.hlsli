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
  uint2 padding;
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
};

struct SkinVertex {
  uint joints[2];
  float4 weights;
};

struct MorphVertex {
  float3 position;
  float3 normal;
};

static const uint cutout = 1;
static const uint two_sided = 2;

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

float3 sky_color(float3 direction)
{
  float up = direction.y;
  float3 above = lerp(frame.horizon, frame.zenith, sqrt(saturate(up)));
  return lerp(above, frame.ground, smoothstep(0, 0.05, -up));
}
