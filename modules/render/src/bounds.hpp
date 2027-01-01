#pragma once

#include <dazzle/render/scene.hpp>

namespace dazzle::detail {

struct Ball {
  Vec3 center;
  /// Negative if there is nothing in it.
  f32 radius = -1;
};

/// What the bounds of a mesh in any pose follow from.
struct MeshBounds {
  Ball whole;
  /// Around the vertices that each joint moves.
  std::vector<Ball> joints;
  /// How far each morph target moves a vertex at most.
  std::vector<f32> morphs;
};

Vec3 apply(const Transform &m, Vec3 p) noexcept;

MeshBounds mesh_bounds(const MeshDesc &desc);

/// Around a mesh as an instance poses it, before the transform of the instance.
Ball posed_bounds(const MeshBounds &mesh, const Instance &instance);

} // namespace dazzle::detail
