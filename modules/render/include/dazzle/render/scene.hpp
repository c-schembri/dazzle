#pragma once

#include <dazzle/gpu/resource.hpp>
#include <dazzle/render/math.hpp>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dazzle {

using Mesh = Handle<struct MeshTag>;
using Material = Handle<struct MaterialTag>;

struct Vertex {
  Vec3 position;
  Vec3 normal{0, 1, 0};
  /// Along u, with the sign of the third axis in w. Only normal maps need it.
  Vec4 tangent{1, 0, 0, 1};
  Vec2 uv;
};

/// One level of detail: a part of the indices of a mesh.
struct MeshLevel {
  u32 first_index = 0;
  u32 index_count = 0;
  /// How far this level strays from the finest one, in the units of the mesh.
  f32 error = 0;
};

/// Triangles whose front is counter-clockwise.
struct MeshDesc {
  std::span<const Vertex> vertices;
  std::span<const u32> indices;
  /// Up to 8, from fine to coarse. None means that all indices are the only level.
  std::vector<MeshLevel> levels;
};

enum class Surface : u8 {
  solid,
  /// Holes where alpha is below MaterialDesc::cutoff.
  cutout,
  /// Mixed with what is behind it. Casts no shadow.
  blended,
};

/// A metal and roughness material. Every texture multiplies the value beside it.
struct MaterialDesc {
  std::array<f32, 4> color{1, 1, 1, 1};
  /// Should have an srgb format.
  Texture color_map;
  f32 roughness = 0.5f;
  f32 metalness = 0;
  /// Occlusion, roughness and metalness in red, green and blue.
  Texture surface_map;
  /// Only red and green are read, so bc5_unorm suits it. Green points up.
  Texture normal_map;
  Vec3 emission;
  Texture emission_map;
  Surface surface = Surface::solid;
  f32 cutoff = 0.5f;
  /// Show the back of triangles too. Cutouts always do.
  bool two_sided = false;
};

/// A mesh somewhere in the world. Mirroring transforms need a two-sided material.
struct Instance {
  Mesh mesh;
  Material material;
  Transform transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  /// Where it was in the last picture, if it moves. Without this it leaves a trail.
  std::optional<Transform> last_transform;
};

/// A light with a place. It is a spotlight if the outer angle is above zero.
struct Light {
  Vec3 position;
  /// Nothing beyond this is lit. Smaller is faster.
  f32 range = 10;
  Vec3 color{1, 1, 1};
  f32 intensity = 1;
  /// Where a spotlight points, with length 1.
  Vec3 direction{0, -1, 0};
  /// Half angles in radians, between which the light fades out.
  f32 inner_angle = 0;
  f32 outer_angle = 0;
  /// A spotlight takes one shadow map of RendererOptions::light_shadows, and any other light takes six. Lights that
  /// find none left, in the order of the scene, shine without shadows.
  bool shadows = false;
};

struct Sun {
  /// From the ground to the sun, of any length.
  Vec3 direction{0.4f, 0.8f, 0.5f};
  Vec3 color{1, 0.96f, 0.9f};
  f32 intensity = 3;
  bool shadows = true;
  /// How far from the camera shadows reach.
  f32 shadow_distance = 150;
};

/// Colours of the sky, which also light whatever the sun does not reach.
struct Sky {
  Vec3 zenith{0.15f, 0.3f, 0.7f};
  Vec3 horizon{0.6f, 0.7f, 0.85f};
  Vec3 ground{0.2f, 0.18f, 0.16f};
};

struct Camera {
  Vec3 position;
  Quat rotation;
  /// From the lower to the upper edge, in radians.
  f32 field_of_view = 1.0f;
  f32 near_distance = 0.05f;
};

/// Everything to draw, once. The renderer keeps no part of it, so one thread can prepare the next scene while another
/// draws this one.
struct Scene {
  Camera camera;
  std::span<const Instance> instances;
  /// Up to 1024. Any number of them may shine on one place.
  std::span<const Light> lights;
  Sun sun;
  Sky sky;
  /// Multiplies all light before it becomes a colour, on top of what automatic exposure finds.
  f32 exposure = 1;
  /// Since the last picture, for automatic exposure.
  f32 seconds = 1.0f / 60;
  /// This picture has nothing to do with the last one, as when the camera jumps.
  bool cut = false;
};

} // namespace dazzle
