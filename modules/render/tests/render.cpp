#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "ranges.hpp"
#include "support.hpp"
#include <dazzle/gpu/image.hpp>
#include <dazzle/render.hpp>

using namespace dazzle;
using namespace dazzle::test;

namespace {

constexpr u32 side = 256;

struct Shape {
  std::vector<Vertex> vertices;
  std::vector<u32> indices;
};

/// From -1 to 1 on every axis.
Shape box()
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
  Studio() : renderer_(Renderer::create(*device, {.shadow_size = 1024}))
  {
    REQUIRE(renderer_);
    target = device.target(side, side, {.format = Format::rgba8_srgb});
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
    if (auto *path = std::getenv("DAZZLE_TEST_PICTURE")) {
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

constexpr Vec3 black{};

} // namespace

TEST_CASE("ranges grow together again")
{
  detail::Ranges ranges(100);
  CHECK(ranges.take(40) == 0u);
  CHECK(ranges.take(40) == 40u);
  CHECK_FALSE(ranges.take(40));
  ranges.give(0, 40);
  CHECK(ranges.take(30) == 0u);
  ranges.give(40, 40);
  ranges.give(0, 30);
  CHECK(ranges.take(100) == 0u);
}

TEST_CASE("cameras look where they are told")
{
  for (Vec3 to : {Vec3{0, 0, -5}, Vec3{0, 0, 5}, Vec3{3, 2, 1}, Vec3{0, 4, 0}, Vec3{0, -4, 0}, Vec3{-5, 0, 0.1f}}) {
    auto forward = rotate(look_at({}, to), {0, 0, -1});
    CHECK(dot(forward, normalize(to)) > 0.9999f);
  }
}

TEST_CASE("the sun lights surfaces, and a box casts its shadow on the floor")
{
  Studio studio;
  // A floor seen from above, with a box that floats over its middle and a sun that stands in the east.
  Instance instances[] = {
    {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
    {studio.cube, studio.white, transform({0, 4, 0})},
  };
  Scene scene{
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = {1, 1, 0}, .color = {1, 1, 1}, .intensity = 3},
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  // Lit floor: 3 * cos 45 * 0.5 / pi, give or take the gloss.
  CHECK(picture.at(0.9f, 0.5f, 0) > 130);
  CHECK(picture.at(0.9f, 0.5f, 0) < 190);
  // The shadow falls 4 to the west, which is 0.18 of the picture.
  CHECK(picture.at(0.5f - 4 / 21.85f, 0.5f, 0) == 0);
  CHECK(picture.at(0.5f + 4 / 21.85f, 0.5f, 0) > 130);
  CHECK(picture.at(0.5f, 0.5f, 0) > 130);
  scene.sun.shadows = false;
  CHECK(studio.draw(scene).at(0.5f - 4 / 21.85f, 0.5f, 0) > 130);
}

TEST_CASE("the GPU draws only what is in view")
{
  Studio studio;
  std::vector<Instance> instances;
  for (u32 i = 0; i < 1000; ++i) {
    auto x = static_cast<f32>(i % 10) - 4.5f;
    auto z = static_cast<f32>(i / 10) - 49.5f;
    instances.push_back({studio.cube, studio.white, transform({x * 3, 0, z * 3}, {}, {0.1f, 0.1f, 0.1f})});
  }
  Scene scene{.camera = {.rotation = {}}, .instances = instances};
  studio.draw(scene);
  auto stats = studio.renderer().stats();
  CHECK(stats.instances == 1000);
  // Half of them are behind the camera, and those at the sides beside the view.
  CHECK(stats.visible > 300);
  CHECK(stats.visible < 500);
  CHECK(stats.shadow_draws > 0);
  scene.camera.position = {0, 500, 0};
  studio.draw(scene);
  CHECK(studio.renderer().stats().visible == 0);
}

TEST_CASE("coarse levels replace fine ones far away")
{
  Studio studio;
  auto shape = box();
  // The coarse level is only the front of the box, and two red triangles more would be seen from the side.
  auto count = static_cast<u32>(shape.indices.size());
  auto mesh = studio.mesh({
    .vertices = shape.vertices,
    .indices = shape.indices,
    .levels = {{0, count, 0}, {24, 6, 0.1f}},
  });
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {1, 0, 0}});
  auto seen = [&](f32 distance) {
    // Looking along x, where the coarse level has nothing to show.
    Instance instance{mesh, glow, transform({distance, 0, 0})};
    Scene scene{
      .camera = {.rotation = look_at({}, {1, 0, 0}), .field_of_view = 0.5f},
      .instances = std::span(&instance, 1),
      .sky = {black, black, black},
    };
    return studio.draw(scene).at(0.5f, 0.5f, 0) > 100;
  };
  CHECK(seen(10));
  CHECK_FALSE(seen(100));
}

TEST_CASE("lights shine within their range and cone")
{
  Studio studio;
  Instance floor{studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})};
  std::vector<Light> lights;
  // Many that reach nothing, so that the one that counts is not in the first word.
  for (u32 i = 0; i < 700; ++i) {
    lights.push_back({.position = {0, -50, 0}, .range = 1});
  }
  lights.push_back({.position = {-5, 2, 0}, .range = 6, .color = {1, 0, 0}, .intensity = 20});
  lights.push_back({
    .position = {5, 4, 0},
    .range = 10,
    .color = {0, 0, 1},
    .intensity = 80,
    .inner_angle = 0.3f,
    .outer_angle = 0.4f,
  });
  Scene scene{
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = std::span(&floor, 1),
    .lights = lights,
    .sun = {.intensity = 0},
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  auto place = [](f32 x) {
    return 0.5f + x / 21.85f;
  };
  CHECK(picture.at(place(-5), 0.5f, 0) > 100);
  CHECK(picture.at(place(-5), 0.5f, 2) < 60);
  CHECK(picture.at(place(5), 0.5f, 2) > 100);
  CHECK(picture.at(place(5), 0.5f, 0) < 60);
  CHECK(picture.at(place(8), 0.5f, 2) == 0);
  CHECK(picture.at(place(-10.5f), 0.05f, 0) == 0);
}

TEST_CASE("cutouts have holes and blended surfaces mix, in any order")
{
  Studio studio;
  // Left half clear, right half opaque.
  std::array<u32, 2> texels{rgba(255, 255, 255, 0), rgba(255, 255, 255, 255)};
  auto map = studio.device->create_texture({.format = Format::rgba8_srgb, .width = 2, .height = 1});
  REQUIRE(map);
  CHECK(studio.device->upload(*map, std::as_bytes(std::span(texels))));
  auto glow = [&](Vec3 color, Surface surface, f32 alpha = 1, Texture texture = {}) {
    return studio.material({.color = {0, 0, 0, alpha}, .color_map = texture, .emission = color, .surface = surface});
  };
  auto red = glow({0.5f, 0, 0}, Surface::blended, 0.5f);
  auto green = glow({0, 0.5f, 0}, Surface::blended, 0.5f);
  auto holes = glow({0, 0, 0.5f}, Surface::cutout, 1, *map);
  auto flat = [](f32 y, f32 z) {
    return transform({0, y, z}, {}, {1, 1, 0.01f});
  };
  // Above, green in front of red, listed in the wrong order. Below, a cutout.
  Instance instances[] = {
    {studio.cube, green, flat(1.2f, -5)},
    {studio.cube, red, flat(1.2f, -6)},
    {studio.cube, holes, flat(-1.2f, -5)},
  };
  Scene scene{
    .camera = {.field_of_view = 1},
    .instances = instances,
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  auto red_part = picture.at(0.5f, 0.28f, 0);
  auto green_part = picture.at(0.5f, 0.28f, 1);
  CHECK(red_part > 60);
  CHECK(green_part > red_part + 20);
  CHECK(picture.at(0.4f, 0.72f, 2) == 0);
  CHECK(picture.at(0.6f, 0.72f, 2) > 100);
  studio.device->destroy(*map);
}

TEST_CASE("meshes give their room back, and bad ones are refused")
{
  TestDevice device;
  auto shape = box();
  auto renderer = Renderer::create(*device, {.vertex_limit = 48, .index_limit = 72, .shadow_size = 64});
  REQUIRE(renderer);
  MeshDesc desc{.vertices = shape.vertices, .indices = shape.indices};
  auto first = renderer->create_mesh(desc);
  CHECK(first);
  CHECK(renderer->create_mesh(desc));
  CHECK(renderer->create_mesh(desc).error() == Errc::out_of_memory);
  CHECK(renderer->create_mesh({}).error() == Errc::invalid_argument);
  u32 outside[] = {0, 1, 99};
  CHECK(renderer->create_mesh({.vertices = shape.vertices, .indices = outside}).error() == Errc::invalid_argument);
  renderer->destroy(first.value_or(Mesh{}));
  auto target = device.target(64, 64, {.format = Format::rgba8_srgb});
  for (u32 i = 0; i < 8; ++i) {
    device.frame([&](Frame &frame) {
      CHECK(renderer->draw(frame, {}, target));
    });
  }
  CHECK(renderer->create_mesh(desc));
}
