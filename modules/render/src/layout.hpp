#pragma once

#include <dazzle/gpu/resource.hpp>
#include <dazzle/render/math.hpp>
#include <cstddef>

/// The layouts of shaders/scene.hlsli.
namespace dazzle::detail {

constexpr u32 cascade_count = 4;
constexpr u32 cluster_grid[3] = {16, 9, 24};
constexpr u32 light_words = 32;
constexpr u32 light_limit = light_words * 32;
constexpr u32 decal_words = 32;
constexpr u32 decal_limit = decal_words * 32;
constexpr u32 cluster_words = light_words + decal_words;
constexpr u32 level_limit = 8;

/// Four columns.
using Matrix = std::array<Vec4, 4>;

struct FrameData {
  Matrix view_projection;
  Matrix view;
  std::array<Matrix, cascade_count> cascades;
  std::array<f32, cascade_count> cascade_texels;
  std::array<f32, cascade_count> cascade_ends;
  Vec3 camera;
  f32 exposure;
  Vec3 sun_direction;
  u32 shadows;
  Vec3 sun_color;
  u32 shadow_map;
  Vec3 zenith;
  u32 encode_srgb;
  Vec3 horizon;
  u32 light_count;
  Vec3 ground;
  u32 clusters;
  Vec2 projection;
  Vec2 size;
  u32 instances;
  u32 meshes;
  u32 materials;
  u32 lights;
  u32 vertices;
  f32 cluster_near;
  f32 cluster_far;
  f32 near_distance;
  Matrix last_view_projection;
  Vec2 jitter;
  u32 step;
  u32 occlusion;
  u32 auto_exposure;
  f32 bloom;
  u32 light_views;
  u32 light_shadow_map;
  Vec3 fog_color;
  f32 fog_density;
  f32 fog_falloff;
  f32 fog_sun;
  u32 skins;
  u32 morphs;
  u32 joints;
  u32 morph_weights;
  u32 hdr;
  f32 paper_nits;
  f32 maximum_nits;
  u32 decals;
  u32 decal_count;
  f32 mip_bias;
  Vec2 output_size;
  u32 environment;
  f32 environment_levels;
  Vec2 environment_turn;
  f32 environment_strength;
  u32 last_light;
  u32 scene_depth;
  u32 bounced;
  u32 bounce_guide;
  u32 indices;
  u32 ray_scene;
  u32 last_guide;
  u32 mirrors;
  u32 clouds;
  u32 detail;
  u32 cloud_shadow;
  Vec2 cloud_center;
  f32 cloud_reach;
  f32 cloud_bottom;
  f32 cloud_darkness;
  f32 cloud_top;
  u32 program;
  u32 last_program;
  u32 program_materials;
  u32 extras;
  u32 sets;
  u32 parts;
  u32 transparent;
  u32 sky_waves;
  f32 fog_sky;
  u32 solid_light;
  u32 solid_depth;
  f32 contact;
  f32 fog_sides;
  f32 fog_lamps;
  u32 fog_volume;
  f32 fog_reach;
  u32 probes;
  u32 probe_count;
  u32 probe_look;
  u32 unused;
  std::array<std::array<f32, 4>, 9> environment_waves;
};

static_assert(sizeof(FrameData) % 16 == 0);
static_assert(offsetof(FrameData, environment_waves) % 16 == 0);
static_assert(offsetof(FrameData, cloud_center) % 16 == 8);

/// Half spaces that a view may need. Those that it does not use stay zero and hold everything.
constexpr u32 plane_limit = 12;

struct CullView {
  std::array<Vec4, plane_limit> planes;
  f32 level_scale;
  u32 mode;
  u32 pyramid;
  u32 hidden;
  Matrix pyramid_view;
  Vec4 eye;
  Vec2 pyramid_projection;
  Vec2 pyramid_size;
  f32 pyramid_near;
  f32 coarse;
  u32 resting;
  u32 has_pyramid;
};

// Matrices begin at a multiple of 16 bytes in HLSL.
static_assert(offsetof(CullView, pyramid_view) % 16 == 0);

struct CullConstants {
  u32 count;
  u32 arguments;
  u32 counts;
  u32 view;
  u32 first_argument;
  u32 buckets;
  u32 meshlets;
  u32 jobs;
  u32 first_job;
  u32 job_limit;
  u32 dispatches;
  u32 draws;
  u32 bucket_count;
};

struct DrawCounts {
  u32 instances;
  u32 triangles;
  u32 jobs;
  u32 lost;
};

/// What the entries of sets.hlsl read.
struct SetConstants {
  u32 view;
  u32 first_group;
  u32 group_count;
  u32 set_count;
  u32 models;
  u32 draws;
  u32 draw_count;
  u32 limit;
  u32 found;
  u32 sorted;
  u32 places;
  u32 counts;
  u32 arguments;
  u32 dispatches;
  u32 totals;
  u32 first;
};

/// Light probes in a box.
struct GpuProbes {
  Transform inverse;
  Transform transform;
  std::array<u32, 3> counts;
  u32 columns;
  /// Half of the sides of the box, in metres.
  Vec3 half_size;
  f32 fade;
  u32 light;
  u32 distances;
  /// How far surfaces count as in front of themselves, in metres.
  f32 shift;
};

struct GpuSet {
  u32 instances;
  u32 counts;
  u32 count_place;
  u32 limit;
  u32 first_group;
};

struct GpuModel {
  Vec3 center;
  f32 radius = 0;
  u32 first_part = 0;
  u32 part_count = 0;
};

struct GpuPart {
  u32 mesh;
  u32 material;
  f32 near_distance;
  f32 far_distance;
  f32 fade;
  u32 draw;
  u32 fading_draw;
  u32 shadows;
};

/// The triangles of a level of a mesh.
struct GpuSetDraw {
  u32 first_index;
  u32 index_count;
};

/// What each draw reads about the thing it draws.
struct Which {
  u32 instance = 0;
  u32 set = no_index;
  u32 part = 0;
  f32 fade = 1;
};

/// Meshlets of an instance that the GPU looks at together.
struct MeshletJob {
  u32 instance;
  u32 first;
  std::array<u32, 2> mask;
};

/// At most this many draws come from a job: run_limit in cull.hlsl.
constexpr u32 job_draws = 5;

struct GpuInstance {
  Transform transform;
  Transform last_transform;
  u32 mesh;
  u32 material;
  Vec3 center;
  f32 radius;
  u32 joints;
  u32 last_joints;
  u32 morph_weights;
  u32 morph_count;
  u32 posed;
  std::array<f32, 4> values;
  u32 moves;
};

struct GpuMesh {
  u32 first_vertex = 0;
  u32 level_count = 0;
  std::array<u32, level_limit> first_index{};
  std::array<u32, level_limit> index_count{};
  std::array<f32, level_limit> error{};
  u32 first_skin = 0;
  u32 first_morph = 0;
  u32 vertex_count = 0;
  std::array<u32, level_limit> first_meshlet{};
  std::array<u32, level_limit> meshlet_count{};
  u32 first_extra = 0;
  u32 extra_stride = 0;
};

constexpr u32 cutout_flag = 1;
constexpr u32 two_sided_flag = 2;
constexpr u32 blended_flag = 4;
constexpr u32 soft_flag = 8;
constexpr u32 hair_flag = 16;
constexpr u32 unpainted_flag = 32;

/// What rays can choose between: what hides everything behind it, and what does not.
constexpr u8 solid_mask = 1;
constexpr u8 see_through_mask = 2;

struct GpuMaterial {
  std::array<f32, 4> color{};
  Vec3 emission;
  f32 roughness = 0;
  f32 metalness = 0;
  f32 cutoff = 0;
  u32 color_map = 0;
  u32 surface_map = 0;
  u32 normal_map = 0;
  u32 emission_map = 0;
  u32 flags = 0;
  u32 height_map = 0;
  f32 height = 0;
  f32 coat = 0;
  f32 coat_roughness = 0;
  Vec3 sheen;
  f32 sheen_roughness = 0;
  Vec3 scatter;
  u32 bucket = 0;
  u32 constants = 0;
  f32 reach = 0;
  Vec3 translucency;
};

struct GpuDecal {
  Transform inverse;
  std::array<f32, 4> color;
  Vec3 center;
  f32 radius;
  Vec3 from;
  u32 color_map;
  f32 roughness;
  f32 metalness;
  u32 normal_map;
  u32 emission_map;
  Vec3 emission;
};

struct GpuParticle {
  Vec3 position;
  f32 size;
  std::array<f32, 4> color;
  f32 turn;
  f32 glow;
  u32 map;
  f32 softness;
};

struct GpuEmitter {
  Vec3 position;
  f32 radius;
  Vec3 velocity;
  f32 spread;
  Vec3 direction;
  f32 speed;
  Vec3 acceleration;
  f32 drag;
  Vec3 wind;
  f32 variety;
  std::array<f32, 4> start_color;
  std::array<f32, 4> end_color;
  f32 start_size;
  f32 end_size;
  f32 rate;
  f32 life;
  /// The oldest particle that is drawn, its age, and how many follow.
  u32 first;
  f32 first_age;
  u32 count;
  u32 seed;
  f32 spin;
  f32 glow;
  f32 softness;
  u32 map;
};

static_assert(sizeof(GpuEmitter) == 160);

struct GpuLight {
  Vec3 position;
  f32 range;
  Vec3 color;
  f32 cos_outer;
  Vec3 direction;
  f32 cos_inner;
  u32 shadow;
  u32 point_light;
};

} // namespace dazzle::detail
