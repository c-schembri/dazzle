#pragma once

#include "support.hpp"
#include <dazzle/gpu/image.hpp>
#include <dazzle/render.hpp>
#include <cmath>
#include <format>

namespace dazzle::test {

inline constexpr u32 side = 256;

struct Shape {
  std::vector<Vertex> vertices;
  std::vector<u32> indices;
};

/// From -1 to 1 on every axis.
inline Shape box()
{
  Shape out;
  Vec3 axes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (u32 face = 0; face < 6; ++face) {
    auto normal = axes[face / 2] * (face % 2 ? -1.0f : 1.0f);
    auto u = axes[(face / 2 + 1) % 3];
    auto v = cross(normal, u);
    auto first = static_cast<u32>(out.vertices.size());
    for (auto corner : {Vec2{-1, -1}, Vec2{1, -1}, Vec2{1, 1}, Vec2{-1, 1}}) {
      out.vertices.push_back({
        .position = normal + u * corner.x + v * corner.y,
        .normal = normal,
        .tangent = {u.x, u.y, u.z, 1},
        .uv = {corner.x * 0.5f + 0.5f, 0.5f - corner.y * 0.5f},
      });
    }
    for (u32 index : {0, 1, 2, 0, 2, 3}) {
      out.indices.push_back(first + index);
    }
  }
  return out;
}

/// With a radius of 1, from the top in rings.
inline Shape ball(u32 rings = 24, u32 sides = 48)
{
  Shape out;
  for (u32 ring = 0; ring <= rings; ++ring) {
    auto down = static_cast<f32>(ring) / static_cast<f32>(rings);
    for (u32 i = 0; i <= sides; ++i) {
      auto around = static_cast<f32>(i) / static_cast<f32>(sides);
      auto angle = around * 6.2831853f;
      auto slope = down * 3.1415927f;
      Vec3 normal{std::sin(slope) * std::sin(angle), std::cos(slope), std::sin(slope) * std::cos(angle)};
      out.vertices.push_back({
        .position = normal,
        .normal = normal,
        .tangent = {std::cos(angle), 0, -std::sin(angle), 1},
        .uv = {around, down},
      });
    }
  }
  for (u32 ring = 0; ring < rings; ++ring) {
    for (u32 i = 0; i < sides; ++i) {
      auto corner = ring * (sides + 1) + i;
      auto below = corner + sides + 1;
      for (auto index : {corner, below, corner + 1, corner + 1, below, below + 1}) {
        out.indices.push_back(index);
      }
    }
  }
  return out;
}

struct Picture {
  std::vector<u32> pixels;

  /// Red, green or blue at a place from 0 to 1, from the upper left.
  i32 at(f32 x, f32 y, u32 channel) const
  {
    auto index = static_cast<u32>(y * side) * side + static_cast<u32>(x * side);
    return pixels.size() == side * side ? static_cast<i32>(pixels[index] >> channel * 8 & 255) : -1;
  }
};

class Studio {
public:
  /// Without what blurs or darkens, so that tests can tell what each pixel should be.
  static constexpr RendererOptions plain{
    .shadow_size = 1024,
    .antialiasing = false,
    .ambient_occlusion = false,
    .bloom = 0,
  };

  explicit Studio(const RendererOptions &options = plain) : renderer_(Renderer::create(*device, options))
  {
    REQUIRE(renderer_);
    target = device.target(side, side, {.format = options.target});
    auto shape = box();
    cube = mesh({.vertices = shape.vertices, .indices = shape.indices});
    white = material({.color = {0.5f, 0.5f, 0.5f, 1}, .roughness = 1});
  }

  Renderer &renderer()
  {
    return *renderer_;
  }

  Mesh mesh(const MeshDesc &desc)
  {
    auto made = renderer_->create_mesh(desc);
    REQUIRE(made);
    return made.value_or(Mesh{});
  }

  /// With colours as they are, and no smaller levels.
  Texture texture(u32 width, u32 height, std::span<const u32> texels)
  {
    auto made = device->create_texture({.format = Format::rgba8_unorm, .width = width, .height = height});
    REQUIRE(made);
    if (!made) {
      return {};
    }
    CHECK(device->upload(*made, std::as_bytes(texels)));
    return *made;
  }

  Material material(const MaterialDesc &desc)
  {
    auto made = renderer_->create_material(desc);
    REQUIRE(made);
    return made.value_or(Material{});
  }

  Picture draw(const Scene &scene)
  {
    Readback readback;
    device.frame([&](Frame &frame) {
      CHECK(renderer_->draw(frame, scene, target));
      readback = frame.read_back(target);
    });
    Picture out{device.read<u32>(readback)};
    if (auto *folder = std::getenv("DAZZLE_TEST_PICTURE")) {
      static u32 number = 0;
      auto path = std::format("{}/{:03}.png", folder, number++);
      CHECK(save_png(path, std::as_bytes(std::span(out.pixels)), side, side));
    }
    return out;
  }

  TestDevice device;
  Texture target;
  Mesh cube;
  Material white;

private:
  Result<Renderer> renderer_;
};

inline constexpr Vec3 black{};

} // namespace dazzle::test
