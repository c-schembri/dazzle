#pragma once

#include <dazzle/render/scene.hpp>

namespace dazzle::detail {

constexpr u32 meshlet_vertex_limit = 64;
constexpr u32 meshlet_triangle_limit = 124;
/// The GPU looks at this many at once.
constexpr u32 meshlet_group = 64;

/// A few neighbouring triangles that the GPU can leave out together. They follow each other in the indices.
struct GpuMeshlet {
  Vec3 center;
  f32 radius = 0;
  /// A cone around the normals of all triangles, with the cosine of its half angle. That is -1 if they face everywhere.
  Vec3 axis;
  f32 spread = -1;
  u32 first_index = 0;
  u32 index_count = 0;
};

/// Part of the meshlets of a mesh.
struct MeshletLevel {
  u32 first = 0;
  u32 count = 0;
};

struct Meshlets {
  std::vector<GpuMeshlet> all;
  /// None at all where a level is too small to gain anything, or shares indices with another.
  std::vector<MeshletLevel> levels;
};

/// At most this many come from so many indices.
constexpr u32 meshlet_limit(u32 indices)
{
  return indices / 32 + 1;
}

/// Divide every level of a valid mesh, and sort its triangles to match.
Meshlets build_meshlets(std::span<const Vertex> vertices, std::span<u32> indices, std::span<const MeshLevel> levels);

} // namespace dazzle::detail
