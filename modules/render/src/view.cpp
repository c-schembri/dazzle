#include "view.hpp"
#include <algorithm>

namespace dazzle {

Quat look_at(Vec3 from, Vec3 to, Vec3 up) noexcept
{
  auto back = normalize(from - to);
  auto side = cross(up, back);
  // Any side will do when looking straight up or down.
  auto right = normalize(length(side) > 1e-5f ? side : cross({0, 0, back.y > 0 ? -1.0f : 1.0f}, back));
  auto above = cross(back, right);
  auto trace = right.x + above.y + back.z;
  if (trace > 0) {
    auto s = std::sqrt(trace + 1) * 2;
    return {(above.z - back.y) / s, (back.x - right.z) / s, (right.y - above.x) / s, s / 4};
  }
  if (right.x > above.y && right.x > back.z) {
    auto s = std::sqrt(1 + right.x - above.y - back.z) * 2;
    return {s / 4, (above.x + right.y) / s, (back.x + right.z) / s, (above.z - back.y) / s};
  }
  if (above.y > back.z) {
    auto s = std::sqrt(1 + above.y - right.x - back.z) * 2;
    return {(above.x + right.y) / s, s / 4, (back.y + above.z) / s, (back.x - right.z) / s};
  }
  auto s = std::sqrt(1 + back.z - right.x - above.y) * 2;
  return {(back.x + right.z) / s, (back.y + above.z) / s, s / 4, (right.y - above.x) / s};
}

namespace detail {

namespace {

constexpr Vec4 everything{0, 0, 0, 1};

Vec4 row(const Matrix &m, u32 i)
{
  auto at = [&](const Vec4 &column) {
    return (&column.x)[i];
  };
  return {at(m[0]), at(m[1]), at(m[2]), at(m[3])};
}

// The half space where a * sign + b is not negative, measured in metres.
Vec4 plane(Vec4 a, f32 sign, Vec4 b)
{
  Vec4 sum{a.x * sign + b.x, a.y * sign + b.y, a.z * sign + b.z, a.w * sign + b.w};
  auto size = length({sum.x, sum.y, sum.z});
  return {sum.x / size, sum.y / size, sum.z / size, sum.w / size};
}

} // namespace

Matrix multiply(const Matrix &a, const Matrix &b)
{
  Matrix out;
  for (u32 i = 0; i < 4; ++i) {
    auto &c = b[i];
    auto sum = [&](f32 Vec4::*part) {
      return a[0].*part * c.x + a[1].*part * c.y + a[2].*part * c.z + a[3].*part * c.w;
    };
    out[i] = {sum(&Vec4::x), sum(&Vec4::y), sum(&Vec4::z), sum(&Vec4::w)};
  }
  return out;
}

CameraView camera_view(const Camera &camera, f32 aspect)
{
  auto right = rotate(camera.rotation, {1, 0, 0});
  auto up = rotate(camera.rotation, {0, 1, 0});
  auto back = rotate(camera.rotation, {0, 0, 1});
  auto &p = camera.position;
  CameraView out;
  out.view = {{
    {right.x, up.x, back.x, 0},
    {right.y, up.y, back.y, 0},
    {right.z, up.z, back.z, 0},
    {-dot(right, p), -dot(up, p), -dot(back, p), 1},
  }};
  auto scale = 1 / std::tan(camera.field_of_view / 2);
  out.projection = {scale / aspect, scale};
  Matrix projection{{{out.projection.x, 0, 0, 0}, {0, scale, 0, 0}, {0, 0, 0, -1}, {0, 0, camera.near_distance, 0}}};
  out.view_projection = multiply(projection, out.view);
  auto x = row(out.view_projection, 0);
  auto y = row(out.view_projection, 1);
  auto z = row(out.view_projection, 2);
  auto w = row(out.view_projection, 3);
  out.planes = {plane(x, 1, w), plane(x, -1, w), plane(y, 1, w), plane(y, -1, w), plane(z, -1, w), everything};
  return out;
}

void add_light_views(const Light &light, u32 size, std::vector<CameraView> &out)
{
  constexpr f32 near_distance = 0.02f;
  // A little wider than needed, for the texels around each place.
  auto margin = 1 + 4 / static_cast<f32>(size);
  auto add = [&](Vec3 direction, f32 slope) {
    Camera camera{
      .position = light.position,
      .rotation = look_at({}, direction),
      .field_of_view = 2 * std::atan(slope * margin),
      .near_distance = near_distance,
    };
    out.push_back(camera_view(camera, 1));
    // Nothing beyond the range matters.
    auto forward = normalize(direction);
    out.back().planes[5] = {-forward.x, -forward.y, -forward.z, dot(forward, light.position) + light.range};
  };
  if (light.outer_angle > 0) {
    add(light.direction, std::tan(std::min(light.outer_angle, 1.5f)));
    return;
  }
  Vec3 sides[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  for (auto side : sides) {
    add(side, 1);
  }
}

std::array<Cascade, cascade_count> sun_cascades(const Camera &camera, f32 aspect, const Sun &sun, u32 size)
{
  auto toward = normalize(sun.direction);
  auto right = normalize(cross(std::abs(toward.y) < 0.99f ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, toward));
  auto up = cross(toward, right);
  auto forward = rotate(camera.rotation, {0, 0, -1});
  auto half = std::tan(camera.field_of_view / 2);
  // Squared slope of the corners of the view.
  auto slope = half * half * (1 + aspect * aspect);
  auto near_distance = std::max(camera.near_distance, 0.1f);
  auto far_distance = std::max(sun.shadow_distance, near_distance * 2);

  std::array<Cascade, cascade_count> out;
  auto begin = camera.near_distance;
  for (u32 i = 0; i < cascade_count; ++i) {
    auto part = static_cast<f32>(i + 1) / cascade_count;
    // Between even steps, which waste texels up close, and steps that grow evenly, which leave too few far away.
    auto growing = near_distance * std::pow(far_distance / near_distance, part);
    auto even = near_distance + (far_distance - near_distance) * part;
    auto end = growing * 0.8f + even * 0.2f;

    // The smallest sphere around this part of the view does not change when the camera turns.
    auto middle = end;
    auto radius = end * std::sqrt(slope);
    if (slope < (end - begin) / (end + begin)) {
      middle = (end + begin) * (1 + slope) / 2;
      radius = std::sqrt((end - middle) * (end - middle) + end * end * slope);
    }
    auto texel = 2 * radius / static_cast<f32>(size);
    auto center = camera.position + forward * middle;
    auto x = std::floor(dot(center, right) / texel) * texel;
    auto y = std::floor(dot(center, up) / texel) * texel;
    auto z = dot(center, toward);
    auto s = 1 / radius;
    // Depth is 1 on the side of the sun. What is even nearer to it is pressed flat there.
    out[i].matrix = {{
      {right.x * s, up.x * s, toward.x * s / 2, 0},
      {right.y * s, up.y * s, toward.y * s / 2, 0},
      {right.z * s, up.z * s, toward.z * s / 2, 0},
      {-x * s, -y * s, 0.5f - z * s / 2, 1},
    }};
    auto rx = row(out[i].matrix, 0);
    auto ry = row(out[i].matrix, 1);
    auto rz = row(out[i].matrix, 2);
    auto rw = row(out[i].matrix, 3);
    out[i].planes =
      {plane(rx, 1, rw), plane(rx, -1, rw), plane(ry, 1, rw), plane(ry, -1, rw), plane(rz, 1, {}), everything};
    out[i].texel = texel;
    out[i].end = end;
    begin = end;
  }
  return out;
}

} // namespace detail

} // namespace dazzle
