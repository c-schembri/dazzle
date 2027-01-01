#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "studio.hpp"
#include <cmath>

using namespace dazzle;
using namespace dazzle::test;

namespace {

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

TEST_CASE("bricks carved by a height map look as they did")
{
  Studio studio(RendererOptions{});
  // Rows of two bricks, each row half a brick further, with round edges and mortar between them.
  constexpr u32 size = 128;
  std::vector<u32> colors;
  std::vector<u32> heights;
  for (u32 i = 0; i < size * size; ++i) {
    auto row = i / size / 32;
    auto x = (i % size + row % 2 * 32) % 64;
    auto y = i / size % 32;
    auto edge = static_cast<f32>(std::min({x, 63 - x, y, 31 - y}));
    auto height = std::clamp((edge - 1) / 4, 0.0f, 1.0f);
    bool brick = height > 0.1f;
    colors.push_back(brick ? rgba(170, 75 + row * 8, 55) : rgba(150, 145, 135));
    auto level = static_cast<u32>(std::sqrt(height) * 255);
    heights.push_back(rgba(level, level, level));
  }
  auto wall = studio.material({
    .color_map = studio.texture(size, size, colors),
    .roughness = 0.8f,
    .height_map = studio.texture(size, size, heights),
    .height = 0.06f,
  });
  Instance instances[] = {
    {studio.cube, wall, transform({-1.2f, 0, -4}, rotation({0, 1, 0}, 0.9f))},
    {studio.cube, wall, transform({1.5f, 0, -4.5f}, rotation({0, 1, 0}, -0.2f))},
    {studio.cube, studio.white, transform({0, -1.5f, -4}, {}, {6, 0.5f, 6})},
  };
  Scene scene{
    .camera = {.position = {0, 0.8f, 0}, .rotation = look_at({0, 0.8f, 0}, {0, -0.1f, -4}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = normalize({0.8f, 0.7f, 0.6f}), .intensity = 3},
  };
  compare(settle(studio, scene), "bricks");
}

TEST_CASE("the shadows of clouds on land look as they did")
{
  Studio studio(RendererOptions{});
  auto land = studio.material({.color = {0.25f, 0.4f, 0.15f, 1}, .roughness = 1});
  Instance ground{studio.cube, land, transform({0, -1, 0}, {}, {30000, 1, 30000})};
  Scene scene{
    .camera = {.position = {0, 900, 0}, .rotation = look_at({0, 900, 0}, {0, 500, -2000}), .field_of_view = 1.1f},
    .instances = std::span(&ground, 1),
    .sun = {.direction = normalize({0.4f, 1, -0.5f}), .intensity = 3, .shadows = false},
    .clouds = {.cover = 0.45f},
  };
  compare(settle(studio, scene, 32), "land");
}

TEST_CASE("paint, velvet, skin and wax look as they did")
{
  Studio studio(RendererOptions{});
  auto shape = ball(64, 128);
  auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
  MaterialDesc looks[] = {
    {.color = {0.5f, 0.02f, 0.02f, 1}, .roughness = 0.45f, .metalness = 0.8f, .clear_coat = 1},
    {.color = {0.05f, 0.03f, 0.2f, 1}, .roughness = 1, .sheen = {0.5f, 0.45f, 0.9f}, .sheen_roughness = 0.45f},
    {.color = {0.85f, 0.58f, 0.45f, 1}, .roughness = 0.45f, .scatter_distance = 0.25f},
    {.color = {0.9f, 0.8f, 0.55f, 1}, .roughness = 0.3f, .scatter_distance = 0.5f, .scatter_color = {1, 0.8f, 0.5f}},
  };
  std::vector<Instance> instances{
    {studio.cube,
      studio.material({.color = {0.4f, 0.4f, 0.4f, 1}, .roughness = 0.6f}),
      transform({0, -1, -8}, {}, {12, 1, 12})}};
  for (u32 i = 0; i < 4; ++i) {
    auto x = i % 2 ? 1.15f : -1.15f;
    auto z = i < 2 ? -6.5f : -4.2f;
    instances.push_back({mesh, studio.material(looks[i]), transform({x, 1, z})});
  }
  Scene scene{
    .camera = {.position = {0, 3.6f, 0}, .rotation = look_at({0, 3.6f, 0}, {0, 0.9f, -5.2f}), .field_of_view = 0.85f},
    .instances = instances,
    .sun = {.direction = normalize({1, 0.7f, 0.1f}), .intensity = 3, .shadow_distance = 20},
  };
  compare(settle(studio, scene), "showroom");
}

TEST_CASE("a flight among clouds looks as it did")
{
  Studio studio(RendererOptions{});
  auto shape = ball();
  auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
  auto red = studio.material({.color = {0.8f, 0.1f, 0.05f, 1}, .roughness = 0.4f});
  auto glass = studio.material({.color = {0.1f, 0.5f, 0.9f, 0.5f}, .roughness = 0.2f, .surface = Surface::blended});
  auto land = studio.material({.color = {0.25f, 0.4f, 0.15f, 1}, .roughness = 1});
  Instance instances[] = {
    {studio.cube, land, transform({0, -1, 0}, {}, {30000, 1, 30000})},
    {mesh, red, transform({-60, 2580, -200}, {}, {20, 20, 20})},
    {mesh, glass, transform({30, 2570, -180}, {}, {20, 20, 20})},
    {mesh, red, transform({350, 2500, -1100}, {}, {110, 110, 110})},
    {mesh, glass, transform({-400, 2350, -1200}, {}, {110, 110, 110})},
  };
  Vec3 eye{0, 2600, 0};
  Scene scene{
    .camera = {.position = eye, .rotation = look_at(eye, {0, 2450, -1000}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = normalize({0.7f, 0.6f, 0.3f}), .intensity = 3, .shadows = false},
    .clouds = {.cover = 0.5f},
  };
  compare(settle(studio, scene), "flight");
}

TEST_CASE("see-through things in mirrors look as they did")
{
  Studio studio(RendererOptions{.ray_traced_reflections = true});
  if (!studio.device->capabilities().inline_ray_tracing) {
    return;
  }
  auto shape = ball(64, 128);
  auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
  auto mirror = studio.material({.color = {0.9f, 0.9f, 0.9f, 1}, .roughness = 0.05f, .metalness = 1});
  auto green = studio.material({.color = {0.1f, 0.7f, 0.2f, 1}, .roughness = 0.6f});
  auto blue = studio.material({.color = {0.1f, 0.3f, 0.9f, 0.4f}, .roughness = 0.1f, .surface = Surface::blended});
  auto orange = studio.material({.color = {1, 0.4f, 0.05f, 0.5f}, .roughness = 0.1f, .surface = Surface::blended});
  // A mirror on a wall shows what stands behind the camera.
  Instance instances[] = {
    {studio.cube, studio.white, transform({0, -2, 0}, {}, {12, 1, 12})},
    {studio.cube, mirror, transform({0, 1, -5}, {}, {3, 2, 0.1f})},
    {mesh, green, transform({0, 0.5f, 5}, {}, {1, 1, 1})},
    {mesh, blue, transform({-0.9f, 0.5f, 3.5f}, {}, {0.9f, 0.9f, 0.9f})},
    {studio.cube, orange, transform({0.9f, 0.5f, 3}, {}, {0.7f, 1, 0.05f})},
    {mesh, blue, transform({1.2f, 0, -3.5f}, {}, {0.5f, 0.5f, 0.5f})},
  };
  Scene scene{
    .camera = {.position = {0, 1, 0}, .rotation = look_at({0, 1, 0}, {0, 0.7f, -5}), .field_of_view = 0.9f},
    .instances = instances,
    .sun = {.direction = normalize({0.5f, 1, -0.4f}), .intensity = 3},
  };
  compare(settle(studio, scene), "glass");
}
