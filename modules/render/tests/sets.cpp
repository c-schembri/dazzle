#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "studio.hpp"

using namespace dazzle;
using namespace dazzle::test;

namespace {

constexpr f32 unit = 1 / 21.85f;

/// Seen from above, with a sun in the east.
Scene from_above()
{
  return {
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .sun = {.direction = {1, 1, 0}, .color = {1, 1, 1}, .intensity = 3},
    .sky = {black, black, black},
  };
}

u32 differences(const Picture &a, const Picture &b)
{
  u32 out = 0;
  REQUIRE(a.pixels.size() == b.pixels.size());
  for (std::size_t i = 0; i < std::min(a.pixels.size(), b.pixels.size()); ++i) {
    out += a.pixels[i] != b.pixels[i];
  }
  return out;
}

Model model(Studio &studio, std::span<const ModelPart> parts, f32 fade = 0.1f)
{
  auto made = studio.renderer().create_model({.parts = parts, .fade = fade});
  REQUIRE(made);
  return made.value_or(Model{});
}

InstanceSet set_of(Studio &studio, const InstanceSetDesc &desc)
{
  auto made = studio.renderer().create_instance_set(desc);
  REQUIRE(made);
  return made.value_or(InstanceSet{});
}

} // namespace

TEST_CASE("a set looks like the same instances one by one")
{
  Studio studio;
  auto shape = ball();
  auto round = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
  auto red = studio.material({.color = {0.8f, 0.1f, 0.1f, 1}, .roughness = 1});
  auto both = studio.material({.color = {0.1f, 0.1f, 0.8f, 1}, .roughness = 1, .two_sided = true});
  ModelPart boxes[] = {{studio.cube, red}};
  ModelPart balls[] = {{round, both}, {studio.cube, studio.white}};
  Model models[] = {model(studio, boxes), model(studio, balls)};
  std::vector<Instance> single{{studio.cube, studio.white, transform({0, -3, 0}, {}, {20, 1, 20})}};
  std::vector<SetInstance> things;
  for (u32 i = 0; i < 300; ++i) {
    auto x = static_cast<f32>(i % 20) - 9.5f;
    auto z = static_cast<f32>(i / 20) - 7;
    auto place = transform({x, 0, z}, rotation({1, x, z}, x + z), {0.3f, 0.2f, 0.4f});
    things.push_back({.transform = place, .model = models[i % 2].index});
    if (i % 2) {
      single.push_back({round, both, place});
      single.push_back({studio.cube, studio.white, place});
    } else {
      single.push_back({studio.cube, red, place});
    }
    // Empty places show nothing.
    things.push_back({.transform = place});
  }
  // Two sets, so that the GPU has to tell them apart.
  InstanceSet sets[] = {
    set_of(studio, {.instances = std::span(things).first(200)}),
    set_of(studio, {.instances = std::span(things).subspan(200), .capacity = 1000}),
  };
  Light lamp{.position = {2, 5, 2}, .range = 20, .color = {1, 1, 1}, .intensity = 30, .shadows = true};
  auto scene = from_above();
  scene.lights = {&lamp, 1};
  scene.instances = single;
  studio.draw(scene);
  auto expected = studio.draw(scene);
  auto wanted = studio.renderer().stats();
  scene.instances = std::span(single).first(1);
  scene.sets = sets;
  studio.draw(scene);
  auto found = studio.draw(scene);
  auto stats = studio.renderer().stats();
  CHECK(differences(expected, found) < 20);
  // Sets look at things as a whole, and not at their parts.
  CHECK(stats.visible >= wanted.visible);
  CHECK(stats.triangles >= wanted.triangles);
  CHECK(stats.lost == 0);
  // Nothing but sets, too.
  scene.instances = {};
  CHECK(studio.draw(scene).at(0.5f - 0.5f * unit, 0.5f, 0) >= 0);
}

TEST_CASE("single things in a set change, go and come")
{
  Studio studio;
  ModelPart parts[] = {{studio.cube, studio.white}};
  auto box = model(studio, parts);
  std::vector<SetInstance> things;
  for (u32 i = 0; i < 4; ++i) {
    things.push_back({.transform = transform({static_cast<f32>(i) * 4 - 6, 0, 0}), .model = box.index});
  }
  auto set = set_of(studio, {.instances = std::span(things).first(3), .capacity = 4});
  auto scene = from_above();
  scene.sets = {&set, 1};
  auto shows = [&](const Picture &picture, f32 x, f32 z) {
    return picture.at(0.5f + x * unit, 0.5f + z * unit, 0) > 100;
  };
  auto picture = studio.draw(scene);
  CHECK(shows(picture, -6, 0));
  CHECK(shows(picture, -2, 0));
  CHECK(shows(picture, 2, 0));
  CHECK_FALSE(shows(picture, 6, 0));
  auto &renderer = studio.renderer();
  renderer.update(set, 3, std::span(things).subspan(3));
  SetInstance moved{.transform = transform({-2, 0, 5}), .model = box.index};
  renderer.update(set, 1, {&moved, 1});
  SetInstance nothing;
  renderer.update(set, 0, {&nothing, 1});
  picture = studio.draw(scene);
  CHECK_FALSE(shows(picture, -6, 0));
  CHECK_FALSE(shows(picture, -2, 0));
  CHECK(shows(picture, -2, 5));
  CHECK(shows(picture, 2, 0));
  CHECK(shows(picture, 6, 0));
  renderer.resize(set, 3);
  picture = studio.draw(scene);
  CHECK(shows(picture, 2, 0));
  CHECK_FALSE(shows(picture, 6, 0));
  renderer.resize(set, 0);
  CHECK_FALSE(shows(studio.draw(scene), 2, 0));
  renderer.destroy(set);
  CHECK_FALSE(renderer.create_model({}));
  CHECK_FALSE(renderer.create_instance_set({}));
  CHECK_FALSE(renderer.create_instance_set({.instances = things, .capacity = 3}));
}

TEST_CASE("models change with distance, and fade between their parts")
{
  Studio studio;
  auto red = studio.material({.color = {0.8f, 0, 0, 1}, .roughness = 1});
  auto blue = studio.material({.color = {0, 0, 0.8f, 1}, .roughness = 1});
  ModelPart parts[] = {
    {.mesh = studio.cube, .material = red, .far_distance = 20},
    {.mesh = studio.cube, .material = blue, .near_distance = 20, .far_distance = 40},
  };
  auto box = model(studio, parts);
  // The same at twice the size changes at twice the distance.
  for (f32 size : {1.0f, 2.0f}) {
    SetInstance thing{.transform = transform({}, {}, {size, size, size}), .model = box.index};
    auto set = set_of(studio, {.instances = {&thing, 1}});
    auto draw = [&](f32 distance) {
      auto scene = from_above();
      scene.camera.position = {0, distance * size, 0};
      scene.camera.field_of_view = 2 * std::atan(1 / (distance - 1));
      scene.sun = {.direction = {0, 1, 0}, .intensity = 3};
      scene.sets = {&set, 1};
      auto picture = studio.draw(scene);
      // The parts of the picture that are red and blue.
      std::array<f32, 2> out{};
      for (auto pixel : picture.pixels) {
        out[0] += (pixel & 255) > 100 ? 1.0f / (side * side) : 0;
        out[1] += (pixel >> 16 & 255) > 100 ? 1.0f / (side * side) : 0;
      }
      return out;
    };
    CHECK(draw(10)[0] > 0.95f);
    CHECK(draw(10)[1] == 0);
    auto middle = draw(21);
    // Every pixel shows one of both.
    CHECK(std::abs(middle[0] - 0.5f) < 0.05f);
    CHECK(std::abs(middle[1] - 0.5f) < 0.05f);
    CHECK(middle[0] + middle[1] > 0.97f);
    CHECK(draw(30)[0] == 0);
    CHECK(draw(30)[1] > 0.95f);
    CHECK(std::abs(draw(42)[1] - 0.5f) < 0.05f);
    CHECK(draw(50)[1] == 0);
  }
}

TEST_CASE("antialiasing blends what fades")
{
  Studio studio({.shadow_size = 512, .ambient_occlusion = false, .bloom = 0});
  auto red = studio.material({.color = {0.8f, 0, 0, 1}, .roughness = 1});
  auto blue = studio.material({.color = {0, 0, 0.8f, 1}, .roughness = 1});
  ModelPart parts[] = {
    {.mesh = studio.cube, .material = red, .far_distance = 20},
    {.mesh = studio.cube, .material = blue, .near_distance = 20},
  };
  auto box = model(studio, parts);
  SetInstance thing{.model = box.index};
  auto set = set_of(studio, {.instances = {&thing, 1}});
  auto scene = from_above();
  scene.camera.position = {0, 21, 0};
  scene.camera.field_of_view = 0.08f;
  scene.sun = {.direction = {0, 1, 0}, .intensity = 3};
  scene.sets = {&set, 1};
  for (u32 i = 0; i < 30; ++i) {
    studio.draw(scene);
  }
  // From picture to picture, nobody should see it flicker.
  auto before = studio.draw(scene);
  auto after = studio.draw(scene);
  i64 sum = 0;
  i32 worst = 0;
  for (std::size_t i = 0; i < before.pixels.size(); ++i) {
    auto change = std::abs(static_cast<i32>(before.pixels[i] & 255) - static_cast<i32>(after.pixels[i] & 255));
    sum += change;
    worst = std::max(worst, change);
  }
  MESSAGE("average change " << static_cast<f64>(sum) / (side * side) << ", worst " << worst);
  CHECK(static_cast<f64>(sum) / (side * side) < 4);
}

TEST_CASE("compute shaders place things, and say how many")
{
  Studio studio;
  ModelPart parts[] = {{studio.cube, studio.white}};
  auto box = model(studio, parts);
  auto buffer = studio.device->create_buffer(
    {.size = 64 * sizeof(SetInstance), .stride = sizeof(SetInstance), .storage = true, .name = "Placed"});
  auto count = studio.device->create_buffer({.size = 8, .stride = 4, .storage = true, .name = "Placed count"});
  REQUIRE(buffer);
  REQUIRE(count);
  if (!buffer || !count) {
    return;
  }
  auto set = set_of(studio, {.buffer = *buffer, .count = *count, .count_place = 1});
  auto place = studio.device.compute("PlaceCS");
  auto scene = from_above();
  scene.sets = {&set, 1};
  for (u32 amount : {2u, 4u, 0u}) {
    Readback readback;
    studio.device.frame([&](Frame &frame) {
      {
        auto pass = frame.compute({.uses = {{*buffer, Access::storage}, {*count, Access::storage}}});
        pass.bind(place);
        pass.constants(
          std::array<u32, 4>{studio.device->storage(*buffer), studio.device->storage(*count), amount, box.index});
        pass.dispatch(1);
      }
      CHECK(studio.renderer().draw(frame, scene, studio.target));
      readback = frame.read_back(studio.target);
    });
    Picture picture{studio.device.read<u32>(readback)};
    for (u32 i = 0; i < 4; ++i) {
      auto x = 0.5f + (static_cast<f32>(i) * 4 - 6) * unit;
      CHECK((picture.at(x, 0.5f, 0) > 100) == (i < amount));
    }
  }
  CHECK_FALSE(studio.renderer().create_instance_set({.buffer = *count}));
}

TEST_CASE("things in sets hide behind walls, and are there at once when the wall goes")
{
  Studio studio;
  ModelPart parts[] = {{studio.cube, studio.white}};
  auto box = model(studio, parts);
  std::vector<SetInstance> things;
  for (u32 i = 0; i < 400; ++i) {
    auto x = static_cast<f32>(i % 20) - 9.5f;
    auto z = static_cast<f32>(i / 20) - 9.5f;
    things.push_back({.transform = transform({x * 0.5f, 0, z * 0.5f}, {}, {0.1f, 0.1f, 0.1f}), .model = box.index});
  }
  auto set = set_of(studio, {.instances = things});
  Instance wall{studio.cube, studio.white, transform({0, 5, 0}, {}, {10, 0.1f, 10})};
  auto scene = from_above();
  scene.sets = {&set, 1};
  auto open = studio.draw(scene);
  studio.draw(scene);
  CHECK(studio.renderer().stats().visible == 400);
  scene.instances = {&wall, 1};
  for (u32 i = 0; i < 3; ++i) {
    studio.draw(scene);
  }
  CHECK(studio.renderer().stats().visible == 1);
  scene.instances = {};
  CHECK(differences(studio.draw(scene), open) == 0);
}

TEST_CASE("a view with too many things leaves some out and says so")
{
  auto options = Studio::plain;
  options.set_limit = 100;
  Studio studio(options);
  ModelPart parts[] = {{studio.cube, studio.white}};
  auto box = model(studio, parts);
  std::vector<SetInstance> things(150, {.transform = transform({}, {}, {0.1f, 0.1f, 0.1f}), .model = box.index});
  auto set = set_of(studio, {.instances = things});
  auto scene = from_above();
  scene.sun.shadows = false;
  scene.sets = {&set, 1};
  scene.cut = true;
  studio.draw(scene);
  studio.draw(scene);
  auto stats = studio.renderer().stats();
  CHECK(stats.visible == 100);
  CHECK(stats.lost == 50);
}
