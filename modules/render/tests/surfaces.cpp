#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "studio.hpp"

using namespace dazzle;
using namespace dazzle::test;

namespace {

/// The layouts of surfaces.hlsl.
struct World {
  Vec3 shift;
  f32 unused = 0;
};

struct Paint {
  Vec3 color{0.5f, 0.5f, 0.5f};
  u32 mode = 1;
  u32 map = no_index;
  f32 sunlight = 1;
  f32 hole = 0;
  f32 through = 0;
  f32 specular = 1;
};

template <class T>
std::span<const std::byte> bytes_of(const T &value)
{
  return std::as_bytes(std::span(&value, 1));
}

SurfaceCode code(const char *name)
{
  auto loaded = SurfaceCode::load(name);
  REQUIRE(loaded);
  return loaded.value_or(SurfaceCode{});
}

SurfaceShader shader(Studio &studio, const char *name, f32 reach = 0)
{
  auto made = studio.renderer().create_surface_shader({.code = code(name), .reach = reach, .name = name});
  REQUIRE(made);
  return made.value_or(SurfaceShader{});
}

/// A floor seen from above with a box over its middle, and a sun in the east.
Scene from_above(std::span<const Instance> instances)
{
  return {
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = {1, 1, 0}, .color = {1, 1, 1}, .intensity = 3},
    .sky = {black, black, black},
  };
}

/// How many pixels differ by more than some steps in any channel.
u32 differences(const Picture &a, const Picture &b, i32 steps)
{
  u32 out = 0;
  REQUIRE(a.pixels.size() == b.pixels.size());
  for (std::size_t i = 0; i < std::min(a.pixels.size(), b.pixels.size()); ++i) {
    bool differs = false;
    for (u32 shift : {0u, 8u, 16u}) {
      auto x = static_cast<i32>(a.pixels[i] >> shift & 255);
      auto y = static_cast<i32>(b.pixels[i] >> shift & 255);
      differs = differs || std::abs(x - y) > steps;
    }
    out += differs;
  }
  return out;
}

/// What one world unit is on the floor in from_above().
constexpr f32 unit = 1 / 21.85f;

} // namespace

TEST_CASE("a surface shader that changes nothing draws the same picture")
{
  Studio studio;
  auto own = shader(studio, "Test");
  std::vector<u32> texels;
  for (u32 i = 0; i < 64; ++i) {
    texels.push_back((i + i / 8) % 2 ? rgba(255, 200, 80) : rgba(40, 90, 250, i % 3 ? 255 : 0));
  }
  auto map = studio.texture(8, 8, texels);
  World world;
  Paint paint{.mode = 0};
  for (auto surface : {Surface::solid, Surface::cutout, Surface::blended}) {
    MaterialDesc desc{.color = {1, 1, 1, 0.8f}, .color_map = map, .roughness = 0.6f, .clear_coat = 0.5f};
    desc.surface = surface;
    auto plain = studio.material(desc);
    desc.shader = own;
    desc.constants = bytes_of(paint);
    auto shaded = studio.material(desc);
    auto draw = [&](Material material) {
      Instance instances[] = {
        {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
        {studio.cube, material, transform({0, 4, 0}, rotation({1, 2, 3}, 0.7f))},
      };
      auto scene = from_above(instances);
      scene.constants = bytes_of(world);
      return studio.draw(scene);
    };
    // Shaders that were compiled apart may round the odd pixel differently.
    CHECK(differences(draw(plain), draw(shaded), 2) < 5);
  }
}

TEST_CASE("a pixel function gets the numbers, textures and vertex data of the program")
{
  Studio studio;
  auto own = shader(studio, "Test");
  World world;
  auto shape = box();
  // The sides of the box that face up are blue, by what comes with the vertices.
  std::vector<Vec4> extra;
  for (auto &vertex : shape.vertices) {
    extra.push_back(vertex.normal.y > 0.5f ? Vec4{0, 0, 1, 0} : Vec4{1, 0, 0, 0});
  }
  auto painted = studio.mesh(
    {.vertices = shape.vertices, .indices = shape.indices, .extra = std::as_bytes(std::span(extra))});
  u32 halves[] = {rgba(255, 255, 255), rgba(0, 0, 0)};
  auto map = studio.texture(2, 1, halves);
  auto draw = [&](const Paint &paint) {
    auto material = studio.material({.roughness = 1, .shader = own, .constants = bytes_of(paint)});
    Instance instance{painted, material, transform({}, {}, {5, 1, 5})};
    instance.values = {0, 1, 0, 0};
    auto scene = from_above({&instance, 1});
    scene.constants = bytes_of(world);
    auto picture = studio.draw(scene);
    studio.renderer().destroy(material);
    return picture;
  };
  auto red = draw({.color = {0.8f, 0, 0}});
  CHECK(red.at(0.5f, 0.5f, 0) > 120);
  CHECK(red.at(0.5f, 0.5f, 2) < 60);
  auto blue = draw({.mode = 2});
  CHECK(blue.at(0.5f, 0.5f, 2) > 120);
  CHECK(blue.at(0.5f, 0.5f, 0) < 60);
  auto green = draw({.mode = 3});
  CHECK(green.at(0.5f, 0.5f, 1) > 120);
  CHECK(green.at(0.5f, 0.5f, 0) < 60);
  auto half = draw({.map = studio.device->sampled(map)});
  // The texture lies along z on this side of the box.
  CHECK(std::abs(half.at(0.5f, 0.4f, 0) - half.at(0.5f, 0.6f, 0)) > 80);
  auto shade = draw({.sunlight = 0});
  CHECK(shade.at(0.5f, 0.5f, 0) == 0);
}

TEST_CASE("holes of a pixel function let light through")
{
  Studio studio;
  auto own = shader(studio, "Test");
  World world;
  auto draw = [&](f32 hole) {
    Paint paint{.hole = hole};
    auto material = studio.material(
      {.roughness = 1, .surface = Surface::cutout, .two_sided = true, .shader = own, .constants = bytes_of(paint)});
    // One wide sheet of a box, flat enough to be seen through.
    Instance instances[] = {
      {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
      {studio.cube, material, transform({0, 4, 0}, {}, {3, 0.01f, 3})},
    };
    auto scene = from_above(instances);
    scene.constants = bytes_of(world);
    return studio.draw(scene);
  };
  auto closed = draw(0);
  auto open = draw(0.3f);
  // The middle of its shadow falls 4 to the west, where the sheet itself hides a part of the floor.
  CHECK(closed.at(0.5f - 4 * unit, 0.5f, 0) < 20);
  CHECK(open.at(0.5f - 4 * unit, 0.5f, 0) > 120);
}

TEST_CASE("a vertex function moves things, their shadows and their bounds")
{
  Studio studio;
  auto own = shader(studio, "Test", 8);
  Paint paint;
  auto material = studio.material({.roughness = 1, .shader = own, .constants = bytes_of(paint)});
  auto draw = [&](Vec3 place, Vec3 shift) {
    Instance instances[] = {
      {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
      {studio.cube, material, transform(place)},
    };
    World world{shift};
    auto scene = from_above(instances);
    scene.constants = bytes_of(world);
    return studio.draw(scene);
  };
  CHECK(differences(draw({2, 4, 1}, {}), draw({0, 4, 0}, {2, 0, 1}), 1) < 20);
  // Where the mesh itself is, nobody would see it.
  CHECK(differences(draw({8, 4, 0}, {}), draw({14, 4, 0}, {-6, 0, 0}), 1) < 20);
}

TEST_CASE("what a vertex function moves leaves no trail")
{
  Studio studio({.shadow_size = 1024, .ambient_occlusion = false, .bloom = 0});
  auto own = shader(studio, "Test", 8);
  Paint paint;
  auto material = studio.material({.roughness = 1, .shader = own, .constants = bytes_of(paint)});
  auto draw = [&](f32 x, bool cut, u32 pictures, f32 speed) {
    Picture out;
    for (u32 i = 0; i < pictures; ++i) {
      World world{{x - speed * static_cast<f32>(pictures - 1 - i), 0, 0}};
      Instance instance{studio.cube, material};
      auto scene = from_above({&instance, 1});
      scene.sun.direction = {0, 1, 0};
      scene.sky = {{0, 0.5f, 0}, {0, 0.5f, 0}, {0, 0.5f, 0}};
      scene.constants = bytes_of(world);
      scene.cut = cut && i == 0;
      out = studio.draw(scene);
    }
    return out;
  };
  auto still = draw(3, true, 16, 0);
  auto moving = draw(3, true, 16, 0.3f);
  // Edges may be a little softer.
  CHECK(differences(still, moving, 40) < 30);
}

TEST_CASE("a vertex function makes a surface from nothing but numbers")
{
  Studio studio;
  auto own = shader(studio, "Generated");
  std::vector<u32> indices;
  for (u32 i = 0; i < 64; ++i) {
    auto corner = i / 8 * 9 + i % 8;
    for (auto index : {corner, corner + 9, corner + 1, corner + 1, corner + 9, corner + 10}) {
      indices.push_back(index);
    }
  }
  auto patch = studio.mesh({.indices = indices, .generated = 81, .radius = 6});
  Paint paint{.mode = 3};
  auto material = studio.material({.roughness = 1, .shader = own, .constants = bytes_of(paint)});
  Instance instances[] = {
    {patch, material, transform({-4, 0, 0})},
    {patch, material, transform({4, 0, 0})},
    // A material without functions shows nothing of it.
    {patch, studio.white, transform({0, 0, 6})},
  };
  instances[0].values = {1, 0, 0, 0};
  instances[1].values = {0, 0, 1, 2};
  World world;
  auto scene = from_above(instances);
  scene.constants = bytes_of(world);
  auto picture = studio.draw(scene);
  CHECK(picture.at(0.5f - 4 * unit, 0.5f, 0) > 120);
  CHECK(picture.at(0.5f - 4 * unit, 0.5f, 2) < 60);
  CHECK(picture.at(0.5f + 4 * unit, 0.5f, 2) > 120);
  CHECK(picture.at(0.5f, 0.5f, 0) == 0);
  CHECK(picture.at(0.5f, 0.5f + 6 * unit, 0) == 0);
  // Wrong descriptions are refused.
  auto refused = [&](const MeshDesc &desc) {
    return !studio.renderer().create_mesh(desc);
  };
  CHECK(refused({.indices = indices, .generated = 80}));
  CHECK(refused({.vertices = box().vertices, .indices = indices, .generated = 81}));
  CHECK(refused({.indices = indices, .extra = std::as_bytes(std::span(indices).first(3)), .generated = 81}));
}

TEST_CASE("thin surfaces let light through")
{
  Studio studio;
  auto own = shader(studio, "Test");
  World world;
  auto draw = [&](f32 through) {
    Paint paint{.through = through};
    auto material = studio.material({.roughness = 1, .two_sided = true, .shader = own, .constants = bytes_of(paint)});
    Shape sheet;
    for (auto corner : {Vec2{-1, -1}, Vec2{1, -1}, Vec2{1, 1}, Vec2{-1, 1}}) {
      sheet.vertices.push_back({.position = {corner.x, 0, -corner.y}});
    }
    sheet.indices = {0, 1, 2, 0, 2, 3};
    auto mesh = studio.mesh({.vertices = sheet.vertices, .indices = sheet.indices});
    Instance instance{mesh, material, transform({}, {}, {5, 1, 5})};
    auto scene = from_above({&instance, 1});
    // From below, against the sun.
    scene.camera = {.position = {0, -20, 0}, .rotation = look_at({0, -20, 0}, {}), .field_of_view = 1};
    scene.constants = bytes_of(world);
    return studio.draw(scene);
  };
  CHECK(draw(0).at(0.5f, 0.5f, 1) < 10);
  CHECK(draw(1).at(0.5f, 0.5f, 1) > 80);
}

TEST_CASE("a surface mirrors as much as its shader says")
{
  Studio studio;
  auto own = shader(studio, "Test");
  World world;
  auto draw = [&](f32 specular) {
    Paint paint{.color = black, .specular = specular};
    auto material = studio.material({.roughness = 0.5f, .shader = own, .constants = bytes_of(paint)});
    auto shape = box();
    auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
    Instance instance{mesh, material, transform({0, -1, 0}, {}, {50, 1, 50})};
    // Along the floor, where everything mirrors the most.
    Scene scene{
      .camera = {.position = {0, 1, 8}, .rotation = look_at({0, 1, 8}, {}), .field_of_view = 0.5f},
      .instances = {&instance, 1},
      .sun = {.intensity = 0},
      .sky = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}},
      .constants = bytes_of(world),
    };
    return studio.draw(scene).at(0.5f, 0.5f, 1);
  };
  CHECK(draw(1) > 60);
  CHECK(draw(0) < 6);
}

TEST_CASE("surface shaders can be replaced, and bad ones change nothing")
{
  Studio studio;
  auto own = shader(studio, "Test", 8);
  Paint paint{.color = {0.8f, 0, 0}};
  auto material = studio.material({.roughness = 1, .shader = own, .constants = bytes_of(paint)});
  Instance instance{studio.cube, material, transform({}, {}, {5, 1, 5})};
  World world;
  auto scene = from_above({&instance, 1});
  scene.constants = bytes_of(world);
  auto &renderer = studio.renderer();
  auto before = studio.draw(scene);
  CHECK(renderer.status(own) == PipelineStatus::ready);
  CHECK(before.at(0.5f, 0.5f, 0) > 120);

  auto broken = code("Test");
  broken.pixel = {};
  broken.vertex = Shader(std::span<const std::byte>{});
  CHECK_FALSE(renderer.reload(own, {.code = broken}));
  CHECK(differences(before, studio.draw(scene), 0) == 0);

  CHECK(renderer.reload(own, {.code = code("Green"), .reach = 8, .name = "Green"}));
  auto after = studio.draw(scene);
  CHECK(renderer.status(own) == PipelineStatus::ready);
  CHECK(after.at(0.5f, 0.5f, 0) < 60);
  CHECK(after.at(0.5f, 0.5f, 1) > 120);
  renderer.destroy(material);
  renderer.destroy(own);
  studio.draw(from_above({}));
}
