#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "studio.hpp"
#include <cmath>

using namespace dazzle;
using namespace dazzle::test;

namespace {

Shape ball()
{
  constexpr u32 rings = 24;
  constexpr u32 sides = 48;
  Shape out;
  for (u32 ring = 0; ring <= rings; ++ring) {
    auto down = static_cast<f32>(ring) / rings;
    for (u32 i = 0; i <= sides; ++i) {
      auto around = static_cast<f32>(i) / sides;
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

/// Compare with a stored picture, which came from software rendering. With DAZZLE_UPDATE_PICTURES set, store this one.
void compare(const Picture &picture, const char *name)
{
  CAPTURE(name);
  auto path = std::format("{}/{}.png", DAZZLE_TEST_PICTURES, name);
  auto pixels = std::as_bytes(std::span(picture.pixels));
  if (std::getenv("DAZZLE_UPDATE_PICTURES")) {
    CHECK(save_png(path, pixels, side, side));
    return;
  }
  auto stored = load_image(path);
  REQUIRE(stored);
  if (!stored || stored->pixels.size() != pixels.size()) {
    FAIL_CHECK("The stored picture is missing or has another size");
    return;
  }
  u64 sum = 0;
  u32 wrong = 0;
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    i32 most = 0;
    for (std::size_t channel = 0; channel < 3; ++channel) {
      auto apart = std::abs(static_cast<i32>(pixels[i + channel]) - static_cast<i32>(stored->pixels[i + channel]));
      most = std::max(most, apart);
      sum += static_cast<u64>(apart);
    }
    wrong += most > 24;
  }
  // Cards round and filter a little differently, mostly along edges.
  CHECK(static_cast<f64>(sum) / (side * side * 3) < 1);
  CHECK(wrong < side * side / 200);
}

/// Balls from smooth to rough and from metal to paint, on a floor.
struct Table {
  explicit Table(Studio &studio)
  {
    auto shape = ball();
    auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
    auto floor = studio.material({.color = {0.6f, 0.6f, 0.6f, 1}, .roughness = 0.3f});
    instances.push_back({studio.cube, floor, transform({0, -1, -8}, {}, {12, 1, 12})});
    for (u32 i = 0; i < 8; ++i) {
      auto column = static_cast<f32>(i % 4);
      auto row = static_cast<f32>(i / 4);
      auto material = studio.material({
        .color = {0.9f, 0.5f, 0.2f, 1},
        .roughness = 0.1f + column * 0.25f,
        .metalness = 1 - row,
      });
      instances.push_back({mesh, material, transform({column * 2.2f - 3.3f, 0.9f, -9 + row * 2.5f}, {}, {1, 1, 1})});
    }
    scene = {
      .camera = {.position = {0, 4, 0}, .rotation = look_at({0, 4, 0}, {0, 0.5f, -8}), .field_of_view = 1},
      .instances = instances,
      .sun = {.direction = normalize({0.6f, 1, 0.5f}), .intensity = 3},
    };
  }

  Table(const Table &) = delete;
  Table &operator=(const Table &) = delete;

  std::vector<Instance> instances;
  Scene scene;
};

Picture settle(Studio &studio, const Scene &scene, u32 count = 16)
{
  Picture picture;
  for (u32 i = 0; i < count; ++i) {
    picture = studio.draw(scene);
  }
  return picture;
}

} // namespace

TEST_CASE("materials in the sun look as they did")
{
  Studio studio(RendererOptions{});
  Table table(studio);
  compare(settle(studio, table.scene), "sun");
}

TEST_CASE("lamps, decals, fog and particles look as they did")
{
  Studio studio(RendererOptions{});
  Table table(studio);
  Light lights[] = {
    {.position = {-3, 2.5f, -7}, .color = {1, 0.3f, 0.2f}, .intensity = 12, .shadows = true},
    {
      .position = {3, 4, -6},
      .color = {0.3f, 0.5f, 1},
      .intensity = 30,
      .direction = {0, -1, 0},
      .inner_angle = 0.3f,
      .outer_angle = 0.5f,
      .shadows = true,
    },
  };
  Decal decal{
    .transform = transform({0, 0, -5}, rotation({1, 0, 0}, -1.5707963f), {1.5f, 0.5f, 1}),
    .color = {0.9f, 0.8f, 0.1f, 1},
  };
  Particle particles[] = {
    {.position = {-1, 2.5f, -7}, .size = 0.6f, .color = {1, 0.5f, 0.1f, 1}, .glow = 1},
    {.position = {1, 2.5f, -7}, .size = 0.8f, .color = {0.3f, 0.3f, 0.3f, 0.7f}},
  };
  auto &scene = table.scene;
  scene.lights = lights;
  scene.decals = std::span(&decal, 1);
  scene.particles = particles;
  scene.fog = {.density = 0.03f, .color = {0.3f, 0.35f, 0.4f}};
  scene.sun.intensity = 0.3f;
  scene.sky = {{0.05f, 0.06f, 0.1f}, {0.1f, 0.1f, 0.12f}, {0.03f, 0.03f, 0.03f}};
  compare(settle(studio, scene), "night");
}

TEST_CASE("clouds and a fountain look as they did")
{
  Studio studio(RendererOptions{});
  Emitter fountain{
    .position = {0, -2, -10},
    .spread = 0.2f,
    .speed = 9,
    .acceleration = {0, -9.81f, 0},
    .rate = 3000,
    .life = 2,
    .time = 4,
    .start_size = 0.06f,
    .end_size = 0.15f,
    .end_color = {0.6f, 0.8f, 1, 0.3f},
  };
  Scene scene{
    .camera = {.rotation = look_at({}, {0, 2, -6}), .field_of_view = 1},
    .emitters = std::span(&fountain, 1),
    .sun = {.direction = normalize({0.6f, 1, 0.5f}), .intensity = 3},
    .clouds = {.cover = 0.5f},
  };
  compare(settle(studio, scene, 32), "clouds");
}

TEST_CASE("light and mirrors that use rays look as they did")
{
  RendererOptions options{.ray_traced_light = true, .ray_traced_reflections = true};
  Studio studio(options);
  if (!studio.device->capabilities().inline_ray_tracing) {
    return;
  }
  Table table(studio);
  auto red = studio.material({.color = {0.8f, 0.1f, 0.1f, 1}, .roughness = 0.9f});
  table.instances.push_back({studio.cube, red, transform({-6, 2, -8}, {}, {0.2f, 3, 6})});
  // This one is behind the camera and shows only in mirrors.
  table.instances.push_back({studio.cube, red, transform({0, 3, 5}, {}, {4, 3, 0.2f})});
  table.scene.instances = table.instances;
  compare(settle(studio, table.scene, 48), "rays");
}
