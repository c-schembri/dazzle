#include "environment.hpp"
#include <cmath>

namespace dazzle::detail {

std::array<std::array<f32, 4>, 9> environment_waves(std::span<const Vec3> pixels, u32 width, u32 height)
{
  constexpr f64 pi = 3.14159265358979;
  f64 sums[9][3]{};
  for (u32 y = 0; y < height; ++y) {
    auto down = (y + 0.5) / height * pi;
    // Rows near the poles cover less of the sphere.
    auto area = (std::cos(y * pi / height) - std::cos((y + 1) * pi / height)) * 2 * pi / width;
    for (u32 x = 0; x < width; ++x) {
      auto around = ((x + 0.5) / width - 0.5) * 2 * pi;
      auto dx = std::sin(around) * std::sin(down);
      auto dy = std::cos(down);
      auto dz = -std::cos(around) * std::sin(down);
      const f64 waves[9] = {
        0.282095,
        0.488603 * dy,
        0.488603 * dz,
        0.488603 * dx,
        1.092548 * dx * dy,
        1.092548 * dy * dz,
        0.315392 * (3 * dy * dy - 1),
        1.092548 * dx * dz,
        0.546274 * (dx * dx - dz * dz),
      };
      auto &light = pixels[std::size_t{y} * width + x];
      for (u32 i = 0; i < 9; ++i) {
        sums[i][0] += waves[i] * area * light.x;
        sums[i][1] += waves[i] * area * light.y;
        sums[i][2] += waves[i] * area * light.z;
      }
    }
  }
  // What the cosine leaves of each wave, and the constant of the wave itself, so that shaders need not know it.
  constexpr f64 scale[9] = {
    0.282095,
    0.488603 * 2 / 3,
    0.488603 * 2 / 3,
    0.488603 * 2 / 3,
    1.092548 / 4,
    1.092548 / 4,
    0.315392 / 4,
    1.092548 / 4,
    0.546274 / 4,
  };
  std::array<std::array<f32, 4>, 9> out{};
  for (u32 i = 0; i < 9; ++i) {
    for (u32 channel = 0; channel < 3; ++channel) {
      out[i][channel] = static_cast<f32>(sums[i][channel] * scale[i]);
    }
  }
  return out;
}

} // namespace dazzle::detail
