// The layouts of src/layout.hpp.
#include <dazzle/bindings.hlsli>

static const uint cascade_count = 4;
static const uint3 cluster_grid = uint3(16, 9, 24);
static const uint light_words = 32;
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
};

ConstantBuffer<FrameData> frame : register(b1);

struct Instance {
  row_major float3x4 transform;
  row_major float3x4 last_transform;
  uint mesh;
  uint material;
};

struct Mesh {
  float3 center;
  float radius;
  uint first_vertex;
  uint level_count;
  uint first_index[8];
  uint index_count[8];
  float error[8];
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

float3 sky_color(float3 direction)
{
  float up = direction.y;
  float3 above = lerp(frame.horizon, frame.zenith, sqrt(saturate(up)));
  return lerp(above, frame.ground, smoothstep(0, 0.05, -up));
}
