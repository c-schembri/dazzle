#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "studio.hpp"

using namespace dazzle;
using namespace dazzle::test;

namespace {

/// Metres in the middle of a picture from_above(), as a part of its width.
constexpr f32 unit = 1 / 21.85f;

/// The ground from 20 metres above, with north at the top and a sun straight above.
Scene from_above(std::span<const Instance> instances)
{
  return {
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = {0, 1, 0}, .color = {1, 1, 1}, .intensity = 2},
    .sky = {black, black, black},
  };
}

/// The largest difference of any pixel, and how many differ by more than some steps.
struct Difference {
  i32 most = 0;
  u32 count = 0;
};

Difference difference(const Picture &a, const Picture &b, i32 steps = 2)
{
  Difference out;
  REQUIRE(a.pixels.size() == b.pixels.size());
  for (std::size_t i = 0; i < std::min(a.pixels.size(), b.pixels.size()); ++i) {
    i32 most = 0;
    for (u32 shift : {0u, 8u, 16u}) {
      auto x = static_cast<i32>(a.pixels[i] >> shift & 255);
      auto y = static_cast<i32>(b.pixels[i] >> shift & 255);
      most = std::max(most, std::abs(x - y));
    }
    out.most = std::max(out.most, most);
    out.count += most > steps;
  }
  return out;
}

Texture table(Studio &studio, u32 size, auto &&change)
{
  std::vector<u32> texels;
  for (u32 i = 0; i < size * size * size; ++i) {
    std::array<f32, 3> color{
      static_cast<f32>(i % size) / static_cast<f32>(size - 1),
      static_cast<f32>(i / size % size) / static_cast<f32>(size - 1),
      static_cast<f32>(i / size / size) / static_cast<f32>(size - 1),
    };
    color = change(color);
    u32 texel = 255u << 24;
    for (u32 j = 0; j < 3; ++j) {
      texel |= static_cast<u32>(std::lround(color[j] * 255)) << j * 8;
    }
    texels.push_back(texel);
  }
  auto made = studio.device->create_texture({
    .kind = TextureKind::volume,
    .format = Format::rgba8_unorm,
    .width = size,
    .height = size,
    .depth = size,
  });
  REQUIRE(made);
  if (!made) {
    return {};
  }
  CHECK(studio.device->upload(*made, std::as_bytes(std::span(texels))));
  return *made;
}

} // namespace

TEST_CASE("decals bend surfaces, glow, and leave some materials alone")
{
  Studio studio;
  auto calm = studio.material({.color = {0.5f, 0.5f, 0.5f, 1}, .roughness = 1, .decals = false});
  Instance instances[] = {
    {studio.cube, studio.white, transform({-5, -1, 0}, {}, {5, 1, 10})},
    {studio.cube, calm, transform({5, -1, 0}, {}, {5, 1, 10})},
  };
  auto scene = from_above(instances);
  auto down = rotation({1, 0, 0}, -1.5707963f);
  auto before = studio.draw(scene);

  SUBCASE("light")
  {
    // The left half of the map glows.
    std::array<u32, 2> halves{0xffffffff, 0xff000000};
    auto map = studio.texture(2, 1, halves);
    Decal decals[] = {
      {.transform = transform({-5, 0, 0}, down, {3, 3, 1}),
        .color = {0, 0, 0, 0},
        .emission = {0, 0.3f, 0},
        .emission_map = map},
      {.transform = transform({5, 0, 0}, down, {3, 3, 1}), .color = {1, 0, 0, 1}, .emission = {0, 1, 0}},
      // Without a map alpha says where, and there is none here.
      {.transform = transform({-5, 0, 7}, down, {2, 2, 1}), .color = {0, 0, 0, 0}, .emission = {0, 1, 0}},
    };
    scene.decals = decals;
    auto after = studio.draw(scene);
    auto left = 0.5f - 7 * unit;
    CHECK(after.at(left, 0.5f, 1) > before.at(left, 0.5f, 1) + 30);
    CHECK(std::abs(after.at(left, 0.5f, 0) - before.at(left, 0.5f, 0)) <= 1);
    CHECK(after.at(0.5f - 3 * unit, 0.5f, 1) == before.at(0.5f - 3 * unit, 0.5f, 1));
    CHECK(after.at(0.5f + 5 * unit, 0.5f, 0) == before.at(0.5f + 5 * unit, 0.5f, 0));
    CHECK(after.at(0.5f - 5 * unit, 0.5f + 7 * unit, 1) == before.at(0.5f - 5 * unit, 0.5f + 7 * unit, 1));
  }
  SUBCASE("slopes")
  {
    // Everything leans towards the top of the picture, which is north.
    std::array<u32, 1> lean{0xff80da80};
    auto map = studio.texture(1, 1, lean);
    Decal decal{
      .transform = transform({-5, 0, 0}, down, {3, 3, 1}),
      .color = {0.5f, 0.5f, 0.5f, 1},
      .roughness = 1,
      .normal_map = map,
    };
    scene.decals = {&decal, 1};
    auto x = 0.5f - 5 * unit;
    scene.sun.direction = {0, 1, -1};
    auto leaning = studio.draw(scene);
    auto facing = leaning.at(x, 0.5f, 1);
    // It casts no shadows on itself.
    for (f32 y : {0.41f, 0.44f, 0.47f, 0.53f, 0.56f, 0.59f}) {
      CHECK(std::abs(leaning.at(x, y, 1) - facing) <= 2);
    }
    scene.sun.direction = {0, 1, 1};
    auto away = studio.draw(scene).at(x, 0.5f, 1);
    decal.normal_map = {};
    auto flat = studio.draw(scene).at(x, 0.5f, 1);
    CHECK(facing > flat + 10);
    CHECK(away < flat - 30);
  }
}

TEST_CASE("any number of decals may lie around, and the nearest show")
{
  Studio studio;
  Instance floor{studio.cube, studio.white, transform({0, -1, 0}, {}, {100, 1, 100})};
  auto scene = from_above({&floor, 1});
  auto down = rotation({1, 0, 0}, -1.5707963f);
  // Out of view, so they take no place from others.
  std::vector<Decal> decals(3000, {.transform = transform({0, 0, 90}, down, {1, 1, 1}), .color = {0, 0, 1, 1}});
  decals.push_back({.transform = transform({5, 0, 0}, down, {2, 2, 1}), .color = {1, 0, 0, 1}});
  scene.decals = decals;
  CHECK(studio.draw(scene).at(0.5f + 5 * unit, 0.5f, 2) < 20);
  // In view but farther away: too many for all of them.
  for (std::size_t i = 0; i < 3000; ++i) {
    decals[i].transform = transform({-8, -0.5f, 0}, down, {1, 1, 1});
  }
  scene.decals = decals;
  auto picture = studio.draw(scene);
  CHECK(picture.at(0.5f + 5 * unit, 0.5f, 2) < 20);
  CHECK(picture.at(0.5f + 5 * unit, 0.5f, 0) > 100);
}

TEST_CASE("grading changes the finished colours")
{
  Studio studio;
  Instance floor{
    studio.cube,
    studio.material({.color = {0.6f, 0.3f, 0.1f, 1}, .roughness = 1}),
    transform({0, -1, 0}, {}, {20, 1, 20})};
  auto scene = from_above({&floor, 1});
  auto before = studio.draw(scene);
  auto color = [](const Picture &picture) {
    return std::array<i32, 3>{picture.at(0.5f, 0.5f, 0), picture.at(0.5f, 0.5f, 1), picture.at(0.5f, 0.5f, 2)};
  };
  auto plain = color(before);

  SUBCASE("numbers")
  {
    scene.grading.saturation = 0;
    auto grey = color(studio.draw(scene));
    CHECK(std::abs(grey[0] - grey[2]) <= 1);
    CHECK(grey[0] < plain[0]);
    scene.grading = {.tint = {1, 1, 0}};
    CHECK(color(studio.draw(scene))[2] < 15);
    scene.grading = {.contrast = 2};
    auto hard = color(studio.draw(scene));
    CHECK(hard[0] - hard[2] > plain[0] - plain[2] + 10);
  }
  SUBCASE("tables")
  {
    auto same = table(studio, 16, [](auto color) {
      return color;
    });
    auto swapped = table(studio, 16, [](auto color) {
      return std::array{color[2], color[1], color[0]};
    });
    scene.grading.table = same;
    CHECK(difference(before, studio.draw(scene)).most <= 2);
    scene.grading.table = swapped;
    auto other = color(studio.draw(scene));
    CHECK(std::abs(other[0] - plain[2]) <= 2);
    CHECK(std::abs(other[2] - plain[0]) <= 2);
    // Half the way from nothing to a table.
    scene.grading = mix({}, {.saturation = 1, .table = swapped}, 0.5f);
    auto half = color(studio.draw(scene));
    CHECK(std::abs(half[0] - (plain[0] + plain[2]) / 2) <= 2);
    CHECK(std::abs(half[0] - half[2]) <= 2);
  }
}

TEST_CASE("grading between two places goes evenly")
{
  auto half = mix({.tint = {1, 1, 1}, .contrast = 1}, {.tint = {0, 1, 0.5f}, .contrast = 2, .saturation = 0}, 0.5f);
  CHECK(half.tint == Vec3{0.5f, 1, 0.75f});
  CHECK(half.contrast == 1.5f);
  CHECK(half.saturation == 0.5f);
  CHECK(half.next == 0.5f);
}

TEST_CASE("small things cast shadows where they touch")
{
  // So coarse that a shadow map misses them.
  auto options = Studio::plain;
  options.shadow_size = 64;
  Studio studio(options);
  Instance instances[] = {
    {studio.cube, studio.white, transform({0, -1, 0}, {}, {10, 1, 10})},
    {studio.cube, studio.white, transform({0, 0.1f, 0}, {}, {0.02f, 0.1f, 0.5f})},
  };
  auto scene = from_above(instances);
  scene.camera.position = {0, 2, 0};
  scene.camera.rotation = look_at({0, 2, 0}, {});
  scene.sun.direction = {1, 1, 0};
  auto without = studio.draw(scene);
  options.contact_shadows = true;
  CHECK(studio.renderer().change(options));
  auto with = studio.draw(scene);
  // The sun shines from the right. At a distance of 2 metres the picture is 2.19 wide.
  auto beside = 0.5f - 0.06f / 2.19f;
  CHECK(with.at(beside, 0.5f, 1) < without.at(beside, 0.5f, 1) - 40);
  CHECK(with.at(0.5f + 0.2f, 0.5f, 1) == without.at(0.5f + 0.2f, 0.5f, 1));
  CHECK(with.at(0.5f - 0.3f, 0.5f, 1) == without.at(0.5f - 0.3f, 0.5f, 1));
  // Nothing else changes: an even floor casts none on itself.
  CHECK(difference(with, without).count < side * side / 20);
  options.contact_shadows = false;
  CHECK(studio.renderer().change(options));
  CHECK(difference(studio.draw(scene), without, 0).count == 0);
}

TEST_CASE("haze with shadows")
{
  Studio studio;
  auto options = Studio::plain;
  options.volumetric_fog = true;
  // A floor that ends far away, seen from the side with the sun ahead.
  std::vector<Instance> instances{{studio.cube, studio.white, transform({0, -1, 0}, {}, {400, 1, 400})}};
  Scene scene{
    .camera = {.position = {0, 2, 0}, .rotation = look_at({0, 2, 0}, {0, 3, -10}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = {0, 0.5f, -1}, .color = {1, 0.8f, 0.6f}, .intensity = 2},
    .sky = {{0.1f, 0.2f, 0.4f}, {0.3f, 0.3f, 0.3f}, black},
    .fog = {.density = 0.02f, .color = {0.1f, 0.15f, 0.2f}, .sun = 0.2f, .sun_sides = 0.1f, .reach = 60},
  };
  auto even = studio.draw(scene);

  SUBCASE("without anything in the way it looks as before")
  {
    CHECK(studio.renderer().change(options));
    for (u32 i = 0; i < 3; ++i) {
      CAPTURE(i);
      CHECK(difference(studio.draw(scene), even, 3).count < side * side / 200);
    }
    // Also with a sky in it, and when it reaches past everything.
    scene.fog.sky = 1;
    scene.fog.reach = 1000;
    auto volume = studio.draw(scene);
    CHECK(studio.renderer().change(Studio::plain));
    CHECK(difference(volume, studio.draw(scene), 3).count < side * side / 200);
  }
  SUBCASE("a roof keeps the sun out of it")
  {
    instances.push_back({studio.cube, studio.white, transform({-25, 12, -25}, {}, {25, 0.5f, 50})});
    scene.instances = instances;
    auto flat = studio.draw(scene);
    CHECK(studio.renderer().change(options));
    auto shaded = studio.draw(scene);
    // In front of the sky below the roof, on the left and on the right.
    CHECK(shaded.at(0.3f, 0.5f, 0) < flat.at(0.3f, 0.5f, 0) - 10);
    CHECK(std::abs(shaded.at(0.95f, 0.5f, 0) - flat.at(0.95f, 0.5f, 0)) < 8);
    // Nor does light from above shine through the roof, which ends at the left.
    CHECK(shaded.at(0.2f, 0.1f, 0) < flat.at(0.2f, 0.1f, 0) - 30);
    // It settles instead of wandering.
    Picture last;
    for (u32 i = 0; i < 40; ++i) {
      last = studio.draw(scene);
    }
    CHECK(difference(studio.draw(scene), last, 3).count < side * side / 200);
    CHECK(std::abs(last.at(0.2f, 0.1f, 0) - shaded.at(0.2f, 0.1f, 0)) < 10);
    CHECK(studio.renderer().change(Studio::plain));
    CHECK(difference(studio.draw(scene), flat, 0).count == 0);
  }
  SUBCASE("lamps glow in it")
  {
    Light lamp{.position = {0, 3.5f, -10}, .range = 6, .color = {0, 1, 0}, .intensity = 60};
    scene.sun.intensity = 0;
    scene.lights = {&lamp, 1};
    auto flat = studio.draw(scene);
    CHECK(studio.renderer().change(options));
    auto glowing = studio.draw(scene);
    CHECK(glowing.at(0.5f, 0.42f, 1) > flat.at(0.5f, 0.42f, 1) + 15);
    CHECK(std::abs(glowing.at(0.02f, 0.02f, 1) - flat.at(0.02f, 0.02f, 1)) <= 3);
    // A wall in front of it hides the glow behind.
    instances.push_back({studio.cube, studio.white, transform({0, 3, -3}, {}, {2, 2, 0.1f})});
    scene.instances = instances;
    auto hidden = studio.draw(scene);
    CHECK(hidden.at(0.5f, 0.42f, 1) < glowing.at(0.5f, 0.42f, 1) - 10);
  }
}

namespace {

/// A room of 8 by 4 by 8 metres with thick walls around the origin, whose floor is at 0. A door in its south side may
/// let light in.
struct Room {
  explicit Room(Studio &studio, bool door = false)
  {
    auto wall = studio.material({.color = {0.8f, 0.8f, 0.8f, 1}, .roughness = 1});
    auto red = studio.material({.color = {0.9f, 0.05f, 0.05f, 1}, .roughness = 1});
    auto add = [&](Material material, Vec3 center, Vec3 half) {
      instances.push_back({studio.cube, material, transform(center, {}, half)});
    };
    add(wall, {0, -0.25f, 0}, {4.5f, 0.25f, 4.5f});
    add(wall, {0, 4.25f, 0}, {4.5f, 0.25f, 4.5f});
    add(red, {-4.25f, 2, 0}, {0.25f, 2, 4.5f});
    add(wall, {4.25f, 2, 0}, {0.25f, 2, 4.5f});
    add(wall, {0, 2, -4.25f}, {4, 2, 0.25f});
    if (door) {
      add(wall, {-2.5f, 2, 4.25f}, {1.5f, 2, 0.25f});
      add(wall, {2.5f, 2, 4.25f}, {1.5f, 2, 0.25f});
    } else {
      add(wall, {0, 2, 4.25f}, {4, 2, 0.25f});
    }
    scene = {
      .camera = {.position = {0, 2, 3.5f}, .rotation = look_at({0, 2, 3.5f}, {0, 1.8f, -4}), .field_of_view = 1.5f},
      .instances = instances,
      .sun = {.direction = {0, 1, 0.2f}, .intensity = 2},
      .sky = {{0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}},
      // So that few pictures settle it.
      .seconds = 0.5f,
    };
  }

  Room(const Room &) = delete;
  Room &operator=(const Room &) = delete;

  std::vector<Instance> instances;
  Scene scene;
};

LightProbes probes_in(
  Studio &studio,
  LightProbesDesc desc = {.transform = transform({0, 2, 0}, {}, {4.6f, 2.6f, 4.6f}), .counts = {4, 2, 4}})
{
  auto made = studio.renderer().create_light_probes(desc);
  REQUIRE(made);
  return made.value_or(LightProbes{});
}

/// Draw until all probes looked around so many times.
Picture look_around(Studio &studio, const Scene &scene, u32 rounds, u32 pictures = 2)
{
  Picture out;
  for (u32 i = 0; i < rounds * pictures; ++i) {
    out = studio.draw(scene);
  }
  return out;
}

RendererOptions with_probes(u32 rate = 16)
{
  auto options = Studio::plain;
  options.probe_rate = rate;
  return options;
}

} // namespace

TEST_CASE("light probes keep the light of the sky out of closed rooms")
{
  Studio studio(with_probes());
  Room room(studio);
  auto probes = probes_in(studio);
  auto &scene = room.scene;
  auto before = studio.draw(scene);
  CHECK(before.at(0.5f, 0.5f, 1) > 100);
  scene.probes = {&probes, 1};
  CHECK(studio.renderer().filled(probes) == 0);
  studio.draw(scene);
  CHECK(studio.renderer().filled(probes) == 0.5f);
  auto after = look_around(studio, scene, 3);
  CHECK(studio.renderer().filled(probes) == 1);
  for (Vec2 place : {Vec2{0.5f, 0.5f}, {0.05f, 0.5f}, {0.95f, 0.5f}, {0.5f, 0.95f}, {0.5f, 0.05f}, {0.02f, 0.02f}}) {
    CAPTURE(place.x);
    CAPTURE(place.y);
    CHECK(after.at(place.x, place.y, 1) < 8);
  }
  // Nothing changes outside, right behind the wall.
  scene.camera.position = {0, 2, 12};
  scene.camera.rotation = {};
  auto outside = studio.draw(scene);
  scene.probes = {};
  CHECK(difference(outside, studio.draw(scene), 3).count < side * side / 200);
  studio.renderer().destroy(probes);
}

TEST_CASE("light probes within walls do not make the room forget what the others see")
{
  Studio studio(with_probes());
  Room room(studio);
  // All but those in the middle are in the walls, the floor or the ceiling.
  auto probes = probes_in(studio, {.transform = transform({0, 2, 0}, {}, {5.6f, 3.2f, 5.6f}), .counts = {4, 3, 4}});
  auto &scene = room.scene;
  scene.probes = {&probes, 1};
  auto picture = look_around(studio, scene, 3, 3);
  i32 brightest = 0;
  for (u32 y = 0; y < side; ++y) {
    for (u32 x = 0; x < side; ++x) {
      auto place = Vec2{(static_cast<f32>(x) + 0.5f) / side, (static_cast<f32>(y) + 0.5f) / side};
      brightest = std::max<i32>(brightest, picture.at(place.x, place.y, 1));
    }
  }
  CHECK(brightest < 12);

  // Nor do they darken the edges of a room with light in it, compared to probes that all stand free.
  Light lamp{.position = {0, 2, 0}, .range = 12, .intensity = 12};
  scene.lights = {&lamp, 1};
  auto within = look_around(studio, scene, 6, 3);
  auto free = probes_in(studio);
  scene.probes = {&free, 1};
  auto standing = look_around(studio, scene, 6, 2);
  for (Vec2 place : {Vec2{0.5f, 0.02f}, {0.3f, 0.03f}, {0.5f, 0.36f}, {0.65f, 0.37f}, {0.5f, 0.62f}, {0.95f, 0.2f}}) {
    CAPTURE(place.x);
    CAPTURE(place.y);
    auto wanted = standing.at(place.x, place.y, 1);
    CHECK(wanted > 20);
    CHECK(std::abs(within.at(place.x, place.y, 1) - wanted) < wanted / 5);
  }
}

TEST_CASE("light probes let light bounce")
{
  Studio studio(with_probes());
  Room room(studio);
  auto probes = probes_in(studio);
  auto &scene = room.scene;
  scene.probes = {&probes, 1};
  // A spot on the red wall, whose light reaches the rest only from there.
  Light lamp{
    .position = {1, 2, 0},
    .range = 10,
    .intensity = 60,
    .direction = {-1, 0, 0},
    .inner_angle = 0.2f,
    .outer_angle = 0.3f,
  };
  scene.lights = {&lamp, 1};
  auto lit = look_around(studio, scene, 6);
  CHECK(lit.at(0.95f, 0.5f, 0) > 40);
  CHECK(lit.at(0.95f, 0.5f, 0) > lit.at(0.95f, 0.5f, 1) + 25);

  SUBCASE("and follow changes")
  {
    scene.lights = {};
    // What bounced often takes the longest to go.
    std::vector<i32> steps{lit.at(0.95f, 0.5f, 0)};
    for (u32 i = 0; i < 3; ++i) {
      steps.push_back(look_around(studio, scene, 4).at(0.95f, 0.5f, 0));
      CAPTURE(steps.back());
      CHECK(steps.back() < steps[i] * 3 / 4);
    }
  }
  SUBCASE("until the program stops them")
  {
    CHECK(studio.renderer().change(with_probes(0)));
    look_around(studio, scene, 4);
    auto still = studio.draw(scene);
    scene.lights = {};
    auto later = look_around(studio, scene, 3);
    CHECK(later.at(0.95f, 0.5f, 0) > still.at(0.95f, 0.5f, 0) - 3);
  }
  SUBCASE("but not things that move")
  {
    // It would hide the spot from the probes.
    Instance moving{studio.cube, studio.white, transform({-2, 2, 0}, {}, {0.1f, 2, 4})};
    moving.last_transform = transform({-2.1f, 2, 0}, {}, {0.1f, 2, 4});
    auto instances = room.instances;
    instances.push_back(moving);
    scene.instances = instances;
    lamp.position.x = -2.2f;
    lamp.intensity = 30;
    auto passing = look_around(studio, scene, 8);
    instances.back().last_transform.reset();
    auto resting = look_around(studio, scene, 8);
    CHECK(passing.at(0.95f, 0.5f, 0) > resting.at(0.95f, 0.5f, 0) + 15);
  }
}

TEST_CASE("the sun gets through a door and lights a room with probes")
{
  Studio studio(with_probes());
  Room room(studio, true);
  auto probes = probes_in(studio);
  auto &scene = room.scene;
  scene.sun = {.direction = {0, 0.5f, 1}, .intensity = 6};
  scene.sky = {black, black, black};
  auto before = studio.draw(scene);
  scene.probes = {&probes, 1};
  auto after = look_around(studio, scene, 6);
  // The ceiling sees only what the floor sends up.
  CHECK(before.at(0.5f, 0.1f, 1) < 5);
  CHECK(after.at(0.5f, 0.1f, 1) > 25);
}

TEST_CASE("light probes in a room leave the wall around its door alone from outside")
{
  Studio studio(with_probes());
  Room room(studio, true);
  // As large as the house from outside, with walls of half a metre.
  auto probes = probes_in(
    studio,
    {.transform = transform({0, 2, 0}, {}, {4.5f, 2.5f, 4.5f}), .counts = {6, 3, 6}, .fade = 0.5f});
  auto &scene = room.scene;
  scene.sun.intensity = 0;
  scene.camera.position = {0, 2, 9};
  scene.camera.rotation = {};
  scene.camera.field_of_view = 1;
  auto without = studio.draw(scene);
  scene.probes = {&probes, 1};
  auto with = look_around(studio, scene, 2, 7);
  // The door is 2 metres wide, and the wall 4.5 metres away.
  for (f32 x : {0.1f, 0.2f, 0.25f, 0.27f, 0.73f, 0.75f, 0.8f, 0.9f}) {
    CAPTURE(x);
    CHECK(std::abs(with.at(x, 0.5f, 1) - without.at(x, 0.5f, 1)) <= 1);
  }
  // While the room behind it is darker.
  CHECK(with.at(0.5f, 0.5f, 1) < without.at(0.5f, 0.5f, 1) - 30);
}

TEST_CASE("light probes see sets and take light from surfaces that glow")
{
  Studio studio(with_probes());
  Room room(studio);
  auto probes = probes_in(studio);
  auto glowing = studio.material({.color = {0, 0, 0, 1}, .emission = {0, 3, 0}});
  ModelPart part{.mesh = studio.cube, .material = glowing};
  auto model = studio.renderer().create_model({.parts = {&part, 1}});
  REQUIRE(model);
  if (!model) {
    return;
  }
  SetInstance thing{.transform = transform({0, 0.3f, 0}, {}, {1, 0.3f, 1}), .model = model->index};
  auto set = studio.renderer().create_instance_set({.instances = {&thing, 1}});
  REQUIRE(set);
  if (!set) {
    return;
  }
  auto &scene = room.scene;
  scene.probes = {&probes, 1};
  scene.sets = {&*set, 1};
  auto lit = look_around(studio, scene, 6);
  CHECK(lit.at(0.95f, 0.3f, 1) > 40);
  CHECK(lit.at(0.95f, 0.3f, 1) > lit.at(0.95f, 0.3f, 0) + 20);
}

TEST_CASE("boxes of light probes that overlap, and some that make no sense")
{
  Studio studio(with_probes());
  CHECK(!studio.renderer().create_light_probes({.counts = {0, 1, 1}}));
  CHECK(!studio.renderer().create_light_probes({.counts = {64, 64, 2}}));
  CHECK(!studio.renderer().create_light_probes({.transform = transform({}, {}, {1, 0, 1})}));
  Room room(studio);
  // The land around the house knows nothing of it, and the house comes first.
  auto inside = probes_in(studio);
  auto around = probes_in(
    studio,
    {.transform = transform({0, 10, 0}, rotation({0, 1, 0}, 0.3f), {40, 12, 40}), .counts = {4, 2, 4}});
  LightProbes both[] = {inside, around};
  auto &scene = room.scene;
  scene.probes = both;
  auto picture = look_around(studio, scene, 3, 4);
  CHECK(picture.at(0.5f, 0.5f, 1) < 8);
  // One of them goes while the card may still use it.
  studio.renderer().destroy(around);
  scene.probes = {both, 1};
  CHECK(studio.draw(scene).at(0.5f, 0.5f, 1) < 8);
}
