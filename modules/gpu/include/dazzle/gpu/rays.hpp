#pragma once

#include <dazzle/gpu/pipeline.hpp>

namespace dazzle {

/// Triangles that rays can hit, and where they stand. Everything here needs Capabilities::ray_tracing.
using RayMesh = Handle<struct RayMeshTag>;
using RayScene = Handle<struct RaySceneTag>;
using RayPipeline = Handle<struct RayPipelineTag>;

/// A box around something that an intersection shader, or a loop over a RayQuery, finds the surface of.
struct RayBox {
  std::array<f32, 3> low{};
  std::array<f32, 3> high{};
};

/// Triangles, or boxes if that buffer is set. All geometries of one mesh must be of the same kind.
struct RayGeometry {
  /// Positions are three floats at the start of each vertex.
  Buffer vertices;
  u32 vertex_count = 0;
  u32 vertex_stride = 12;
  u64 vertex_offset = 0;
  /// Empty if every three vertices make a triangle.
  Buffer indices;
  u32 index_count = 0;
  u32 index_size = 4;
  u64 index_offset = 0;
  /// A RayBox every box_stride bytes, which must be a multiple of 8.
  Buffer boxes;
  u32 box_count = 0;
  u32 box_stride = sizeof(RayBox);
  u64 box_offset = 0;
  /// Rays stop here without asking an any-hit shader. Turn off for cut-out textures.
  bool opaque = true;
};

struct RayMeshDesc {
  std::vector<RayGeometry> geometries;
  /// Can follow moving vertices with Frame::update(), which is much faster than building anew.
  bool updatable = false;
  /// Build quickly instead of making rays fast. For meshes that are built every frame.
  bool fast_build = false;
  /// Let Frame::compact() shrink it after it was built, often to half. For meshes that stay for long.
  bool compactable = false;
  std::string name;
};

/// One mesh placed in a scene.
struct RayInstance {
  RayMesh mesh;
  /// Three rows of four: rotation and scale in the first three columns, position in the last.
  std::array<f32, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  /// InstanceID() in shaders, up to 24 bits.
  u32 id = 0;
  /// Rays skip instances whose mask shares no bit with theirs.
  u8 mask = 255;
  /// First hit group of this instance in a RayPipeline.
  u32 hit_group = 0;
  /// Rays also hit the back of triangles.
  bool two_sided = false;
  /// Ask shaders about every hit, even where the geometry is opaque. For one mesh with and without cut-out textures.
  bool ask_shaders = false;
};

/// What happens when a ray hits something. Names are functions in the library, and may be empty.
struct HitGroup {
  std::string closest;
  std::string any;
  std::string intersection;
};

/// Shaders for ComputePass::trace(). Inline rays, as with RayQuery, need no pipeline.
struct RayPipelineDesc {
  /// From an entry that ends in RT.
  Shader library;
  std::vector<std::string> generation;
  std::vector<std::string> misses;
  std::vector<HitGroup> hit_groups;
  u32 payload_size = 32;
  u32 attribute_size = 8;
  /// How deep TraceRay() may nest. Lower is faster.
  u32 recursion = 1;
  std::string name;
};

} // namespace dazzle
