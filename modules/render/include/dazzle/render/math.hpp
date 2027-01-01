#pragma once

#include <dazzle/types.hpp>
#include <array>
#include <cmath>

namespace dazzle {

/// Right-handed, in metres, with y up. Cameras look along their negative z axis.
struct Vec2 {
  f32 x = 0;
  f32 y = 0;
};

struct Vec3 {
  f32 x = 0;
  f32 y = 0;
  f32 z = 0;

  friend Vec3 operator+(Vec3 a, Vec3 b) noexcept
  {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
  }

  friend Vec3 operator-(Vec3 a, Vec3 b) noexcept
  {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
  }

  friend Vec3 operator*(Vec3 a, f32 s) noexcept
  {
    return {a.x * s, a.y * s, a.z * s};
  }

  friend bool operator==(const Vec3 &, const Vec3 &) = default;
};

struct Vec4 {
  f32 x = 0;
  f32 y = 0;
  f32 z = 0;
  f32 w = 0;
};

inline f32 dot(Vec3 a, Vec3 b) noexcept
{
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(Vec3 a, Vec3 b) noexcept
{
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline f32 length(Vec3 v) noexcept
{
  return std::sqrt(dot(v, v));
}

/// A zero vector becomes straight up.
inline Vec3 normalize(Vec3 v) noexcept
{
  auto size = length(v);
  return size > 0 ? v * (1 / size) : Vec3{0, 1, 0};
}

/// A rotation. Its length is 1.
struct Quat {
  f32 x = 0;
  f32 y = 0;
  f32 z = 0;
  f32 w = 1;
};

/// Turns by b first and then by a.
constexpr Quat operator*(Quat a, Quat b) noexcept
{
  return {
    a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
    a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
    a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
    a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
  };
}

inline Vec3 rotate(Quat q, Vec3 v) noexcept
{
  Vec3 axis{q.x, q.y, q.z};
  return v + cross(axis, cross(axis, v) + v * q.w) * 2;
}

/// The rotation by an angle in radians around an axis of length 1.
inline Quat rotation(Vec3 axis, f32 angle) noexcept
{
  auto s = std::sin(angle / 2);
  return {axis.x * s, axis.y * s, axis.z * s, std::cos(angle / 2)};
}

/// Rotation, scale and position as three rows of four, like RayInstance::transform.
using Transform = std::array<f32, 12>;

inline Transform transform(Vec3 position, Quat turn = {}, Vec3 scale = {1, 1, 1}) noexcept
{
  auto x = rotate(turn, {scale.x, 0, 0});
  auto y = rotate(turn, {0, scale.y, 0});
  auto z = rotate(turn, {0, 0, scale.z});
  return {x.x, y.x, z.x, position.x, x.y, y.y, z.y, position.y, x.z, y.z, z.z, position.z};
}

/// The rotation of a camera that looks from one point to another.
Quat look_at(Vec3 from, Vec3 to, Vec3 up = {0, 1, 0}) noexcept;

} // namespace dazzle
