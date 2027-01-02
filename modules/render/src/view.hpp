#pragma once

#include "layout.hpp"
#include <dazzle/render/scene.hpp>

namespace dazzle::detail {

struct CameraView {
  Matrix view;
  Matrix view_projection;
  Vec2 projection;
  std::array<Vec4, plane_limit> planes;
};

struct Cascade {
  Matrix matrix;
  /// Around everything that can cast a shadow into this part of the view.
  std::array<Vec4, plane_limit> planes;
  /// Size of a texel in the world.
  f32 texel = 0;
  /// Distance along the view where the next cascade begins.
  f32 end = 0;
};

/// A light that casts shadows: one view for a spotlight, or one for each side of a cube.
void add_light_views(const Light &light, u32 size, std::vector<CameraView> &out, f32 near_distance = 0.02f);

Matrix multiply(const Matrix &a, const Matrix &b);

/// Depth is 1 at the near distance and falls to 0 infinitely far away.
CameraView camera_view(const Camera &camera, f32 aspect);

/// A box around a ball, and four of them along the view for the shadows of the sun. They move in whole texels, so edges
/// do not shimmer.
Cascade sun_cascade(Vec3 center, f32 radius, Vec3 toward_sun, u32 size);
std::array<Cascade, cascade_count> sun_cascades(const Camera &camera, f32 aspect, const Sun &sun, u32 size);

} // namespace dazzle::detail
