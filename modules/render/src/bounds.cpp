#include "bounds.hpp"
#include <algorithm>

namespace dazzle::detail {

namespace {

/// Around the middle of some points.
template <class F>
Ball ball_around(std::size_t count, F &&point)
{
  if (!count) {
    return {};
  }
  Vec3 low = point(0);
  Vec3 high = low;
  for (std::size_t i = 1; i < count; ++i) {
    Vec3 p = point(i);
    low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
    high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
  }
  Ball out{.center = (low + high) * 0.5f, .radius = 0};
  for (std::size_t i = 0; i < count; ++i) {
    out.radius = std::max(out.radius, length(point(i) - out.center));
  }
  return out;
}

/// Never less than what a transform stretches anything by.
f32 stretch(const Transform &m)
{
  constexpr u32 places[] = {0, 1, 2, 4, 5, 6, 8, 9, 10};
  f32 sum = 0;
  for (auto i : places) {
    sum += m[i] * m[i];
  }
  return std::sqrt(sum);
}

} // namespace

Vec3 apply(const Transform &m, Vec3 p) noexcept
{
  return {
    m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3],
    m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
    m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11],
  };
}

MeshBounds mesh_bounds(const MeshDesc &desc)
{
  MeshBounds out;
  auto count = desc.vertices.size();
  out.whole = ball_around(count, [&](std::size_t i) {
    return desc.vertices[i].position;
  });
  if (desc.generated) {
    out.whole = {desc.center, desc.radius};
  }
  std::vector<std::vector<std::size_t>> moved;
  for (std::size_t i = 0; i < desc.skin.size(); ++i) {
    for (u32 j = 0; j < 4; ++j) {
      std::size_t joint = desc.skin[i].joints[j];
      if (desc.skin[i].weights[j] > 0) {
        moved.resize(std::max(moved.size(), joint + 1));
        moved[joint].push_back(i);
      }
    }
  }
  for (auto &list : moved) {
    out.joints.push_back(ball_around(list.size(), [&](std::size_t i) {
      return desc.vertices[list[i]].position;
    }));
  }
  for (std::size_t i = 0; i < desc.morphs.size(); i += count) {
    f32 farthest = 0;
    for (auto &vertex : desc.morphs.subspan(i, count)) {
      farthest = std::max(farthest, length(vertex.position));
    }
    out.morphs.push_back(farthest);
  }
  return out;
}

Ball posed_bounds(const MeshBounds &mesh, const Instance &instance)
{
  f32 morphed = 0;
  for (std::size_t i = 0; i < std::min(mesh.morphs.size(), instance.morph_weights.size()); ++i) {
    morphed += std::abs(instance.morph_weights[i]) * mesh.morphs[i];
  }
  if (instance.joints.empty() || mesh.joints.empty()) {
    return {mesh.whole.center, mesh.whole.radius + morphed};
  }
  // Every vertex lies between the places where its joints would carry it, so a ball around those holds them all.
  auto for_each_ball = [&](auto &&visit) {
    for (std::size_t i = 0; i < mesh.joints.size(); ++i) {
      auto &joint = mesh.joints[i];
      if (joint.radius >= 0) {
        auto &pose = instance.joints[i];
        visit(apply(pose, joint.center), (joint.radius + morphed) * stretch(pose));
      }
    }
  };
  bool any = false;
  Vec3 low;
  Vec3 high;
  for_each_ball([&](Vec3 center, f32) {
    low = any ? Vec3{std::min(low.x, center.x), std::min(low.y, center.y), std::min(low.z, center.z)} : center;
    high = any ? Vec3{std::max(high.x, center.x), std::max(high.y, center.y), std::max(high.z, center.z)} : center;
    any = true;
  });
  if (!any) {
    return {};
  }
  Ball out{.center = (low + high) * 0.5f, .radius = 0};
  for_each_ball([&](Vec3 center, f32 radius) {
    out.radius = std::max(out.radius, length(center - out.center) + radius);
  });
  return out;
}

} // namespace dazzle::detail
