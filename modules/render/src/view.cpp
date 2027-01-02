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

// The part of a view between two distances, with everything between it and the sun.
std::array<Vec4, plane_limit> caster_planes(
  const Camera &camera,
  Vec2 slopes,
  f32 begin,
  f32 end,
  Vec3 toward,
  f32 margin)
{
  auto right = rotate(camera.rotation, {1, 0, 0});
  auto up = rotate(camera.rotation, {0, 1, 0});
  auto forward = rotate(camera.rotation, {0, 0, -1});
  // From the camera, where numbers are small and exact. Bit 0 is right, bit 1 is up and bit 2 is far.
  std::array<Vec3, 8> corners;
  Vec3 middle{};
  for (u32 i = 0; i < 8; ++i) {
    auto distance = i & 4 ? end : begin;
    corners[i] = (forward + right * (i & 1 ? slopes.x : -slopes.x) + up * (i & 2 ? slopes.y : -slopes.y)) * distance;
    middle = middle + corners[i] * 0.125f;
  }
  std::array<Vec4, plane_limit> out{};
  u32 count = 0;
  auto add = [&](Vec3 normal, Vec3 through) {
    if (dot(normal, middle - through) < 0) {
      normal = normal * -1;
    }
    out[count++] = {normal.x, normal.y, normal.z, margin - dot(normal, through) - dot(normal, camera.position)};
  };
  // For each axis the side at its low end, and the one at its high end.
  bool open[3][2];
  for (u32 axis = 0; axis < 3; ++axis) {
    auto a = 1u << (axis + 1) % 3;
    auto b = 1u << (axis + 2) % 3;
    for (u32 high = 0; high < 2; ++high) {
      auto from = high << axis;
      // Across both diagonals.
      auto normal = normalize(cross(corners[from | a | b] - corners[from], corners[from | a] - corners[from | b]));
      normal = dot(normal, middle - corners[from]) < 0 ? normal * -1 : normal;
      // Whatever lies towards the sun is still inside.
      open[axis][high] = dot(normal, toward) >= 0;
      if (open[axis][high]) {
        add(normal, corners[from]);
      }
    }
  }
  // Where a side that the sun shines through meets one that it does not, a plane towards the sun joins them.
  for (u32 axis = 0; axis < 3; ++axis) {
    auto a = (axis + 1) % 3;
    auto b = (axis + 2) % 3;
    for (u32 i = 0; i < 4; ++i) {
      auto at_a = i & 1;
      auto at_b = i >> 1;
      if (open[a][at_a] == open[b][at_b]) {
        continue;
      }
      auto from = at_a << a | at_b << b;
      auto normal = cross(corners[from | 1u << axis] - corners[from], toward);
      if (auto size = length(normal); size > 1e-6f) {
        add(normal * (1 / size), corners[from]);
      }
    }
  }
  return out;
}

void add_light_views(const Light &light, u32 size, std::vector<CameraView> &out, f32 near_distance)
{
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

Cascade sun_cascade(Vec3 center, f32 radius, Vec3 toward, u32 size)
{
  auto right = normalize(cross(std::abs(toward.y) < 0.99f ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, toward));
  auto up = cross(toward, right);
  Cascade out;
  auto texel = 2 * radius / static_cast<f32>(size);
  auto x = std::floor(dot(center, right) / texel) * texel;
  auto y = std::floor(dot(center, up) / texel) * texel;
  auto z = dot(center, toward);
  auto s = 1 / radius;
  // Depth is 1 on the side of the sun. What is even nearer to it is pressed flat there.
  out.matrix = {{
    {right.x * s, up.x * s, toward.x * s / 2, 0},
    {right.y * s, up.y * s, toward.y * s / 2, 0},
    {right.z * s, up.z * s, toward.z * s / 2, 0},
    {-x * s, -y * s, 0.5f - z * s / 2, 1},
  }};
  auto rx = row(out.matrix, 0);
  auto ry = row(out.matrix, 1);
  auto rz = row(out.matrix, 2);
  auto rw = row(out.matrix, 3);
  out.planes = {plane(rx, 1, rw), plane(rx, -1, rw), plane(ry, 1, rw), plane(ry, -1, rw), plane(rz, 1, {}), everything};
  out.texel = texel;
  return out;
}

std::array<Cascade, cascade_count> sun_cascades(const Camera &camera, f32 aspect, const Sun &sun, u32 size)
{
  auto toward = normalize(sun.direction);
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
    out[i] = sun_cascade(camera.position + forward * middle, radius, toward, size);
    // A few texels more, because lookups move along the normal and reach the texels around that.
    out[i].planes = caster_planes(camera, {half * aspect, half}, begin, end, toward, 6 * out[i].texel);
    out[i].end = end;
    begin = end;
  }
  return out;
}

} // namespace detail

} // namespace dazzle
