#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "meshlets.hpp"
#include "ranges.hpp"
#include "studio.hpp"
#include "view.hpp"
#include <dazzle/render/mesh_streamer.hpp>
#include <atomic>
#include <chrono>
#include <thread>

using namespace dazzle;
using namespace dazzle::test;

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

TEST_CASE("the maps of the sun keep everything that casts a shadow into the view, and little else")
{
  Vec3 directions[] = {{1, 1, 0}, {-0.3f, 0.2f, -1}, {0, 1, 0}, {0.1f, 0.05f, 1}, {-1, 0.4f, 0.6f}};
  Vec3 looks[] = {{0, 0, -1}, {1, -0.4f, 0}, {-0.5f, 0.3f, 0.7f}, {0.1f, -1, 0}};
  Vec3 from{400, 30, -900};
  for (auto toward : directions) {
    for (auto look : looks) {
      Camera camera{.position = from, .rotation = look_at({}, look), .field_of_view = 1};
      auto cascades = detail::sun_cascades(camera, 1.5f, {.direction = toward, .shadow_distance = 300}, 1024);
      auto holds = [&](u32 cascade, Vec3 place) {
        return std::ranges::all_of(cascades[cascade].planes, [&](const Vec4 &plane) {
          return dot({plane.x, plane.y, plane.z}, place) + plane.w >= 0;
        });
      };
      auto begin = camera.near_distance;
      for (u32 i = 0; i < detail::cascade_count; ++i) {
        for (u32 corner = 0; corner < 27; ++corner) {
          auto at = [&](u32 number) {
            return static_cast<f32>(number % 3) / 2;
          };
          auto distance = begin + (cascades[i].end - begin) * at(corner / 9);
          auto slope = std::tan(0.5f);
          Vec3 seen{(at(corner) * 2 - 1) * slope * 1.5f, (at(corner / 3) * 2 - 1) * slope, -1};
          auto place = from + rotate(camera.rotation, seen) * distance;
          for (f32 away : {0.0f, 1.0f, 50.0f, 2000.0f}) {
            CHECK(holds(i, place + normalize(toward) * away));
          }
        }
        // Behind everything that it sees, with the sun in the back of that.
        auto middle = from + rotate(camera.rotation, {0, 0, -1}) * ((begin + cascades[i].end) / 2);
        CHECK_FALSE(holds(i, middle - normalize(toward) * (cascades[i].end * 3)));
        begin = cascades[i].end;
      }
    }
  }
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

TEST_CASE("meshlets hold every triangle once, within their bounds")
{
  auto smooth = ball(40, 80);
  // Triangles that share no vertices.
  Shape loose;
  for (auto index : smooth.indices) {
    loose.indices.push_back(static_cast<u32>(loose.vertices.size()));
    loose.vertices.push_back(smooth.vertices[index]);
  }
  auto triangles_of = [](std::span<const u32> indices) {
    std::vector<std::array<u32, 3>> out;
    for (std::size_t i = 0; i < indices.size(); i += 3) {
      out.push_back({indices[i], indices[i + 1], indices[i + 2]});
    }
    std::ranges::sort(out);
    return out;
  };
  for (auto *shape : {&smooth, &loose}) {
    auto half = static_cast<u32>(shape->indices.size() / 6 * 3);
    auto rest = static_cast<u32>(shape->indices.size()) - half - 30;
    MeshLevel levels[] = {{0, half}, {half, rest}, {half + rest, 30}};
    auto sorted = shape->indices;
    auto meshlets = detail::build_meshlets(shape->vertices, sorted, levels);
    REQUIRE(meshlets.levels.size() == 3);
    CHECK(meshlets.all.size() < detail::meshlet_limit(static_cast<u32>(sorted.size())));
    // The last level is too small.
    CHECK(meshlets.levels[2].count == 0);
    for (auto &level : levels) {
      auto part = std::span(sorted).subspan(level.first_index, level.index_count);
      auto before = std::span(shape->indices).subspan(level.first_index, level.index_count);
      CHECK(triangles_of(part) == triangles_of(before));
    }
    for (u32 i = 0; i < 2; ++i) {
      u32 outside = 0;
      auto next = levels[i].first_index;
      for (u32 j = 0; j < meshlets.levels[i].count; ++j) {
        auto &meshlet = meshlets.all[meshlets.levels[i].first + j];
        CHECK(meshlet.first_index == next);
        CHECK(meshlet.index_count <= detail::meshlet_triangle_limit * 3);
        next += meshlet.index_count;
        for (auto k = meshlet.first_index; k < next; k += 3) {
          std::array<Vec3, 3> places;
          for (u32 corner = 0; corner < 3; ++corner) {
            places[corner] = shape->vertices[sorted[k + corner]].position;
            outside += length(places[corner] - meshlet.center) > meshlet.radius * 1.001f;
          }
          auto normal = cross(places[1] - places[0], places[2] - places[0]);
          if (auto size = length(normal); size > 0 && meshlet.spread > 0) {
            outside += dot(normal * (1 / size), meshlet.axis) < meshlet.spread - 1e-4f;
          }
        }
      }
      CHECK(next == levels[i].first_index + levels[i].index_count);
      CHECK(outside == 0);
    }
  }
  // Levels that share triangles cannot be sorted for both.
  auto sorted = smooth.indices;
  auto count = static_cast<u32>(sorted.size());
  MeshLevel shared[] = {{0, count}, {count / 6 * 3, count / 6 * 3}};
  CHECK(detail::build_meshlets(smooth.vertices, sorted, shared).all.empty());
  CHECK(sorted == smooth.indices);
}

TEST_CASE("leaving out meshlets changes no picture")
{
  // All instances whole, by meshlet, and with room for the meshlets of only some of them.
  std::array<std::vector<Picture>, 3> pictures;
  std::array<u32, 3> triangles{};
  for (u32 kind = 0; kind < 3; ++kind) {
    auto options = Studio::plain;
    options.meshlets = kind;
    options.meshlet_limit = kind == 2 ? 512 : options.meshlet_limit;
    Studio studio(options);
    auto shape = ball(60, 120);
    auto fine = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
    auto thin = studio.material({.color = {0.2f, 0.6f, 0.9f, 1}, .two_sided = true});
    auto turn = rotation(normalize({1, 2, 0.5f}), 0.9f);
    Instance instances[] = {
      {studio.cube, studio.white, transform({0, -3, -10}, {}, {12, 1, 12})},
      {fine, studio.white, transform({-2, 0, -7}, turn, {1.8f, 0.5f, 1})},
      {fine, thin, transform({2, 0, -7}, turn, {0.3f, 1.5f, 1})},
      // A mirrored one, a large one that hides another, and one around the camera.
      {fine, studio.white, transform({0, 2, -8}, turn, {-1, 1, 1})},
      {fine, studio.white, transform({0, 0, -14}, {}, {4, 3, 1})},
      {fine, thin, transform({1, 0, -20}, {}, {2, 2, 2})},
      {fine, thin, transform({0, 0, 0}, {}, {30, 30, 30})},
    };
    Light lamp{.position = {0, 4, -6}, .range = 30, .intensity = 40, .shadows = true};
    Scene scene{
      .instances = instances,
      .lights = std::span(&lamp, 1),
      .sun = {.direction = normalize({0.4f, 1, 0.6f}), .intensity = 2},
    };
    // Every other picture has nothing left to look for, and the rest jump to another side.
    for (u32 i = 0; i < 12; ++i) {
      auto angle = static_cast<f32>(i / 2) * 1.0471976f;
      Vec3 from{std::sin(angle) * 9, static_cast<f32>(i / 2 % 3) * 2 - 1.5f, -8 + std::cos(angle) * 9};
      scene.camera = {.position = from, .rotation = look_at(from, {0, 0, -8}), .field_of_view = 1};
      pictures[kind].push_back(studio.draw(scene));
      triangles[kind] += studio.renderer().stats().triangles;
    }
  }
  for (std::size_t i = 0; i < pictures[0].size(); ++i) {
    CAPTURE(i);
    for (u32 kind : {1u, 2u}) {
      CAPTURE(kind);
      u32 wrong = 0;
      for (std::size_t j = 0; j < pictures[0][i].pixels.size(); ++j) {
        wrong += pictures[0][i].pixels[j] != pictures[kind][i].pixels[j];
      }
      CHECK(wrong == 0);
    }
  }
  CAPTURE(triangles[0]);
  CAPTURE(triangles[1]);
  CAPTURE(triangles[2]);
  CHECK(triangles[1] * 5 < triangles[0] * 4);
  CHECK(triangles[2] < triangles[0]);
  CHECK(triangles[2] > triangles[1]);
}

TEST_CASE("a mesh that keeps its order blends as before")
{
  std::array<Picture, 2> pictures;
  for (u32 meshlets : {0u, 1u}) {
    auto options = Studio::plain;
    options.meshlets = meshlets;
    Studio studio(options);
    auto shape = ball(60, 120);
    auto glass = studio.material({.color = {0.9f, 0.3f, 0.2f, 0.5f}, .surface = Surface::blended, .two_sided = true});
    auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices, .keep_order = true});
    Instance instance{mesh, glass, transform({0, 0, -3}, rotation({1, 0, 0}, 0.7f))};
    pictures[meshlets] = studio.draw({.instances = std::span(&instance, 1)});
  }
  CHECK(pictures[0].at(0.5f, 0.5f, 0) > pictures[0].at(0.02f, 0.02f, 0));
  CHECK(pictures[0].pixels == pictures[1].pixels);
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
  CHECK_FALSE(seen(250));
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
  auto again = renderer->create_mesh(desc);
  CHECK(again);
  // Or at once, for whoever can wait.
  renderer->destroy(again.value_or(Mesh{}));
  CHECK(renderer->create_mesh(desc).error() == Errc::out_of_memory);
  CHECK(renderer->reclaim());
  CHECK(renderer->create_mesh(desc));
}

TEST_CASE("antialiasing smooths edges, and moving things leave no trail")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  Studio studio(options);
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.5f, 0.5f, 0.5f}});
  auto slanted = [](f32 x) {
    return transform({x, 0, -6}, rotation({0, 0, 1}, 0.3f));
  };
  Instance instance{studio.cube, glow, slanted(0)};
  Scene scene{.instances = std::span(&instance, 1), .sun = {.intensity = 0}, .sky = {black, black, black}};
  auto count = [](const Picture &picture, auto &&accept) {
    u32 out = 0;
    for (auto pixel : picture.pixels) {
      out += accept(pixel & 255);
    }
    return out;
  };
  auto between = [](u32 value) {
    return value > 30 && value < 150;
  };
  auto lit = [](u32 value) {
    return value > 30;
  };
  auto first = studio.draw(scene);
  CHECK(count(first, between) == 0);
  Picture smooth;
  for (u32 i = 0; i < 24; ++i) {
    smooth = studio.draw(scene);
  }
  CHECK(count(smooth, between) > 100);
  auto area = count(smooth, lit);

  // Half a metre in each frame is about 20 pixels.
  Picture moved;
  for (u32 i = 1; i <= 6; ++i) {
    instance.last_transform = instance.transform;
    instance.transform = slanted(static_cast<f32>(i) * 0.25f);
    moved = studio.draw(scene);
  }
  CHECK(count(moved, lit) < area * 1.15f);
  CHECK(moved.at(0.2f, 0.5f, 0) == 0);

  // After a cut nothing of the past may show.
  scene.cut = true;
  instance.transform = slanted(0);
  instance.last_transform.reset();
  CHECK(count(studio.draw(scene), between) == 0);
}

TEST_CASE("corners are darker than open ground")
{
  auto options = Studio::plain;
  options.ambient_occlusion = true;
  Studio studio(options);
  Instance instances[] = {
    {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
    {studio.cube, studio.white, transform({0, 1, -1})},
  };
  Scene scene{
    .camera = {.position = {0, 5, 8}, .rotation = look_at({0, 5, 8}, {0, 0, 0}), .field_of_view = 0.8f},
    .instances = instances,
    .sun = {.intensity = 0},
    .sky = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}},
  };
  auto picture = studio.draw(scene);
  // The box stands on the ground at the middle of the picture, and open ground lies in front.
  auto corner = picture.at(0.5f, 0.505f, 0);
  auto open = picture.at(0.5f, 0.9f, 0);
  CHECK(corner > 20);
  CHECK(open > corner + 20);
  auto far_side = picture.at(0.95f, 0.6f, 0);
  CHECK(far_side > open - 12);
}

TEST_CASE("bloom spreads light and keeps its amount")
{
  auto options = Studio::plain;
  options.bloom = 0.2f;
  Studio studio(options);
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {20, 20, 20}});
  Instance instance{studio.cube, glow, transform({0, 0, -20})};
  Scene scene{.instances = std::span(&instance, 1), .sun = {.intensity = 0}, .sky = {black, black, black}};
  auto picture = studio.draw(scene);
  CHECK(picture.at(0.5f, 0.5f, 0) > 200);
  auto beside = picture.at(0.6f, 0.5f, 0);
  auto further = picture.at(0.8f, 0.5f, 0);
  CHECK(beside > 10);
  CHECK(further < beside);
}

TEST_CASE("automatic exposure finds a middle grey at any brightness")
{
  auto options = Studio::plain;
  options.automatic_exposure = true;
  Studio studio(options);
  for (f32 light : {0.01f, 1.0f, 100.0f}) {
    Vec3 color{light, light, light};
    Scene scene{.sun = {.intensity = 0}, .sky = {color, color, color}, .cut = true};
    auto value = studio.draw(scene).at(0.5f, 0.5f, 0);
    // 0.18 in sRGB is 118, and tone mapping takes a little off.
    CHECK(value > 90);
    CHECK(value < 130);
  }
  // Without a cut the eye needs time.
  Scene dark{.sun = {.intensity = 0}, .sky = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}}};
  CHECK(studio.draw(dark).at(0.5f, 0.5f, 0) < 30);
  dark.seconds = 5;
  studio.draw(dark);
  CHECK(studio.draw(dark).at(0.5f, 0.5f, 0) > 90);
}

TEST_CASE("light stays as it is without tone mapping")
{
  auto options = Studio::plain;
  options.tone_mapping = false;
  Studio studio(options);
  Vec3 color{0.25f, 0.25f, 0.25f};
  Scene scene{.sun = {.intensity = 0}, .sky = {color, color, color}, .exposure = 2};
  // 0.5 in sRGB is 188.
  CHECK(std::abs(studio.draw(scene).at(0.5f, 0.5f, 0) - 188) <= 1);
}

TEST_CASE("what stands behind a wall is not drawn, and is there at once when the wall goes")
{
  Studio studio;
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.5f, 0, 0}});
  std::vector<Instance> instances;
  for (u32 i = 0; i < 400; ++i) {
    auto x = static_cast<f32>(i % 20) - 9.5f;
    auto y = static_cast<f32>(i / 20) - 9.5f;
    instances.push_back({studio.cube, glow, transform({x, y, -30}, {}, {0.3f, 0.3f, 0.3f})});
  }
  instances.push_back({studio.cube, studio.white, transform({0, 0, -10}, {}, {8, 8, 0.1f})});
  Scene scene{.instances = instances, .sun = {.intensity = 0, .shadows = false}, .sky = {black, black, black}};
  auto red = [](const Picture &picture) {
    u32 out = 0;
    for (auto pixel : picture.pixels) {
      out += (pixel & 255) > 30;
    }
    return out;
  };
  // Even the first picture finds them, because it looks again after drawing the wall.
  for (u32 i = 0; i < 3; ++i) {
    CHECK(red(studio.draw(scene)) == 0);
  }
  CHECK(studio.renderer().stats().instances == 401);
  CHECK(studio.renderer().stats().visible == 1);

  instances.pop_back();
  scene.instances = instances;
  auto open = red(studio.draw(scene));
  CHECK(studio.renderer().stats().visible == 400);
  scene.cut = true;
  CHECK(red(studio.draw(scene)) == open);
  CHECK(open > 1000);

  // Walking past the edge of the wall must show exactly what drawing everything shows.
  instances.push_back({studio.cube, studio.white, transform({0, 0, -10}, {}, {4, 4, 0.1f})});
  scene.instances = instances;
  for (u32 i = 0; i < 12; ++i) {
    scene.camera.position = {static_cast<f32>(i) * 0.7f - 4, 0, 0};
    scene.cut = false;
    auto seen = studio.draw(scene);
    auto visible = studio.renderer().stats().visible;
    // The wall is new in the first picture, so nothing was known to be hidden.
    CHECK((i == 0 || visible < 400));
    scene.cut = true;
    CHECK(studio.draw(scene).pixels == seen.pixels);
  }
}

TEST_CASE("lamps and spotlights cast shadows")
{
  Studio studio;
  Instance instances[] = {
    {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
    {studio.cube, studio.white, transform({-5, 2, 0}, {}, {0.5f, 0.1f, 0.5f})},
    {studio.cube, studio.white, transform({5, 2, 0}, {}, {0.5f, 0.1f, 0.5f})},
  };
  // Each stands off to the side above a plate, so the camera sees the shadow beside the plate.
  Light lights[] = {
    {.position = {-7, 4, 0}, .range = 15, .intensity = 60, .shadows = true},
    {
      .position = {7, 4, 0},
      .range = 15,
      .intensity = 60,
      .direction = {-1, -1, 0},
      .inner_angle = 0.6f,
      .outer_angle = 0.7f,
      .shadows = true,
    },
  };
  Scene scene{
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = instances,
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  // From a lamp 2 above and 2 beside the plate, the shadow falls 2 beyond it on the ground.
  auto at = [](const Picture &picture, f32 x, f32 z) {
    return picture.at(0.5f + x / 21.85f, 0.5f + z / 21.85f, 0);
  };
  for (u32 i = 0; i < 2; ++i) {
    CAPTURE(i);
    auto way = i ? 1.0f : -1.0f;
    scene.lights = std::span(&lights[i], 1);
    lights[i].shadows = true;
    auto dark = studio.draw(scene);
    CHECK(at(dark, way * 3, 0) == 0);
    CHECK(at(dark, way * 3, 2) > 60);
    CHECK(at(dark, way * 5, 1.5f) > 60);
    lights[i].shadows = false;
    CHECK(at(studio.draw(scene), way * 3, 0) > 60);
  }
  // All six sides of a lamp, without seams on lit ground.
  lights[0].shadows = true;
  lights[0].position = {0, 4, 0};
  scene.lights = std::span(&lights[0], 1);
  auto lit = studio.draw(scene);
  lights[0].shadows = false;
  auto plain = studio.draw(scene);
  for (f32 angle = 0; angle < 6.28f; angle += 0.1f) {
    auto x = std::cos(angle) * 4.2f;
    auto z = std::sin(angle) * 4.2f;
    if (std::abs(z) > 1.5f) {
      CHECK(at(lit, x, z) == at(plain, x, z));
    }
  }
}

TEST_CASE("skeletons and morph targets move meshes and their bounds")
{
  Studio studio;
  auto shape = box();
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.5f, 0, 0}});
  // The right half follows the second joint.
  std::vector<SkinVertex> skin;
  std::vector<MorphVertex> morphs;
  for (auto &vertex : shape.vertices) {
    skin.push_back({.joints = {static_cast<u16>(vertex.position.x > 0), 0, 0, 0}});
    morphs.push_back({.position = {0, vertex.position.y > 0 ? 3.0f : 0.0f, 0}});
  }
  MeshDesc desc{.vertices = shape.vertices, .indices = shape.indices, .skin = skin, .morphs = morphs};
  auto mesh = studio.mesh(desc);
  Instance instance{mesh, glow, transform({0, 0, -12})};
  Scene scene{
    .camera = {.field_of_view = 1},
    .instances = std::span(&instance, 1),
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  // At that distance one metre is about 0.08 of the picture.
  auto lit = [&](f32 x, f32 y) {
    return studio.draw(scene).at(0.5f + x * 0.08f, 0.5f - y * 0.08f, 0) > 50;
  };
  CHECK(lit(0, 0));
  CHECK_FALSE(lit(2, 0));

  Transform joints[] = {transform({}), transform({3, 0, 0})};
  instance.joints = joints;
  CHECK(lit(2, 0));
  CHECK(lit(3.5f, 0));
  CHECK_FALSE(lit(-2, 0));
  f32 weight = 1;
  instance.morph_weights = std::span(&weight, 1);
  CHECK(lit(2, 3.5f));
  weight = 0;
  CHECK_FALSE(lit(2, 3.5f));

  // The pose carries it far to the side of where the mesh was made, and that is where the camera looks.
  for (auto &joint : joints) {
    joint = transform({200, 0, 0});
  }
  scene.camera.position = {200, 0, 0};
  CHECK(lit(0, 0));
  CHECK(studio.renderer().stats().visible == 1);
  scene.camera.position = {};
  CHECK_FALSE(lit(0, 0));
  CHECK(studio.renderer().stats().visible == 0);

  desc.skin = std::span<const SkinVertex>(skin).first(3);
  CHECK(studio.renderer().create_mesh(desc).error() == Errc::invalid_argument);
}

TEST_CASE("moving joints leave no trail")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  Studio studio(options);
  auto shape = box();
  std::vector<SkinVertex> skin(shape.vertices.size());
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.5f, 0.5f, 0.5f}});
  auto mesh = studio.mesh({.vertices = shape.vertices, .indices = shape.indices, .skin = skin});
  Transform now = transform({-2, 0, 0});
  Transform last = now;
  Instance instance{mesh, glow, transform({0, 0, -8})};
  instance.joints = std::span(&now, 1);
  instance.last_joints = std::span(&last, 1);
  Scene scene{.instances = std::span(&instance, 1), .sun = {.intensity = 0}, .sky = {black, black, black}};
  auto count = [](const Picture &picture) {
    u32 out = 0;
    for (auto pixel : picture.pixels) {
      out += (pixel & 255) > 30;
    }
    return static_cast<f32>(out);
  };
  f32 area = 0;
  for (u32 i = 0; i < 8; ++i) {
    area = count(studio.draw(scene));
  }
  CHECK(area > 500);
  for (u32 i = 0; i < 8; ++i) {
    last = now;
    now = transform({static_cast<f32>(i) * 0.4f - 1.6f, 0, 0});
    CHECK(count(studio.draw(scene)) < area * 1.3f);
  }
}

TEST_CASE("fog hides what is far away and lies low")
{
  Studio studio;
  auto red = studio.material({.color = {0, 0, 0, 1}, .emission = {0.7f, 0, 0}});
  Instance instance{studio.cube, red};
  Scene scene{
    .camera = {.field_of_view = 0.5f},
    .instances = std::span(&instance, 1),
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
    .fog = {.density = 0.05f, .falloff = 0.1f, .color = {0, 0, 0.5f}},
  };
  auto at = [&](f32 distance, f32 height) {
    instance.transform = transform({0, height, -distance});
    scene.camera.position = {0, height, 0};
    return studio.draw(scene);
  };
  auto near_by = at(5, 0);
  auto far_away = at(60, 0);
  auto high_up = at(60, 60);
  CHECK(near_by.at(0.5f, 0.5f, 0) > 150);
  CHECK(far_away.at(0.5f, 0.5f, 0) < 70);
  CHECK(far_away.at(0.5f, 0.5f, 2) > 120);
  CHECK(high_up.at(0.5f, 0.5f, 0) > 170);
  CHECK(high_up.at(0.5f, 0.5f, 2) < 40);
}

TEST_CASE("HDR keeps what is brighter than white")
{
  TestDevice device;
  auto options = Studio::plain;
  // The first eight bytes of the picture of an even sky.
  auto draw = [&](f32 light) {
    auto renderer = Renderer::create(*device, options);
    auto target = device.target(4, 4, {.format = options.target});
    Readback readback;
    REQUIRE(renderer);
    device.frame([&](Frame &frame) {
      Vec3 color{light, light, light};
      CHECK(renderer->draw(frame, {.sun = {.intensity = 0}, .sky = {color, color, color}}, target));
      readback = frame.read_back(target);
    });
    device->destroy(target);
    return device.read<u32>(readback).front();
  };
  auto half = [](u32 bits) {
    return std::ldexp(1 + static_cast<f32>(bits & 1023) / 1024, static_cast<i32>(bits >> 10 & 31) - 15);
  };
  // In units of 80 nits, where paper is 200. Tone mapping takes away 0.04 before that.
  options.target = Format::rgba16_float;
  options.color_space = ColorSpace::linear;
  CHECK(half(draw(0.5f) & 0xffff) == doctest::Approx((0.5f - 0.04f) * 200 / 80).epsilon(0.02));
  auto bright = half(draw(4) & 0xffff);
  CHECK(bright > 2.0f * 200 / 80);
  CHECK(bright < 1000.0f / 80);

  // 92 nits on the curve of SMPTE ST 2084.
  options.target = Format::rgb10a2_unorm;
  options.color_space = ColorSpace::hdr10;
  auto p = std::pow(92.0f / 10000, 0.1593017578125f);
  auto code = std::pow((0.8359375f + 18.8515625f * p) / (1 + 18.6875f * p), 78.84375f);
  CHECK(static_cast<f32>(draw(0.5f) & 1023) / 1023 == doctest::Approx(code).epsilon(0.01));
}

TEST_CASE("decals paint the surfaces in their box that face them")
{
  Studio studio;
  Instance floor{studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})};
  // Left half red, right half clear, seen from above with the top of the picture to the north.
  std::array<u32, 2> texels{rgba(255, 0, 0), rgba(0, 255, 0, 0)};
  auto map = studio.device->create_texture({.format = Format::rgba8_srgb, .width = 2, .height = 1});
  REQUIRE(map);
  CHECK(studio.device->upload(*map, std::as_bytes(std::span(texels))));
  auto down = rotation({1, 0, 0}, -1.5707963f);
  std::vector<Decal> decals(40, {.transform = transform({0, -50, 0})});
  decals.push_back({.transform = transform({-4, 0, 0}, down, {3, 3, 0.5f}), .color_map = *map});
  decals.push_back({.transform = transform({6, 0, 0}, down, {2, 2, 0.5f}), .color = {0, 0, 1, 1}});
  // Above the floor, and from below.
  decals.push_back({.transform = transform({0, 3, 7}, down, {2, 2, 0.5f}), .color = {0, 0, 0, 1}});
  decals.push_back(
    {.transform = transform({0, 0, -7}, rotation({1, 0, 0}, 1.5707963f), {2, 2, 0.5f}), .color = {0, 0, 0, 1}});
  Scene scene{
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = std::span(&floor, 1),
    .decals = decals,
    .sun = {.direction = {0, 1, 0}, .color = {1, 1, 1}, .shadows = false},
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  auto at = [&](f32 x, f32 z, u32 channel) {
    return picture.at(0.5f + x / 21.85f, 0.5f + z / 21.85f, channel);
  };
  CHECK(at(-6, 0, 0) > at(-6, 0, 1) + 80);
  CHECK(std::abs(at(-2, 0, 0) - at(-2, 0, 1)) < 10);
  CHECK(at(6, 0, 2) > at(6, 0, 0) + 80);
  CHECK(at(0, 7, 0) > 100);
  CHECK(at(0, -7, 0) > 100);
  studio.device->destroy(*map);
}

TEST_CASE("particles are sorted, hide behind surfaces and fade out near them")
{
  Studio studio;
  std::array<u32, 1> texel{rgba(255, 255, 255)};
  auto map = studio.device->create_texture({.format = Format::rgba8_srgb});
  REQUIRE(map);
  CHECK(studio.device->upload(*map, std::as_bytes(std::span(texel))));
  auto dark = studio.material({.color = {0, 0, 0, 1}, .roughness = 1});
  Instance wall{studio.cube, dark, transform({0, 0, -11}, {}, {20, 20, 1})};
  auto square = [&](Vec3 place, std::array<f32, 4> color, f32 glow = 0, f32 softness = 0) {
    return Particle{.position = place, .size = 1, .color = color, .map = *map, .glow = glow, .softness = softness};
  };
  Particle particles[] = {
    // Green in front of red, listed first.
    square({-2, 0, -5}, {0, 0.5f, 0, 0.75f}),
    square({-2, 0, -6}, {0.5f, 0, 0, 1}),
    // Two that add up.
    square({0, 0, -5}, {0.2f, 0, 0, 1}, 1),
    square({0, 0, -5}, {0, 0, 0.2f, 1}, 1),
    // Behind the wall.
    square({0, 6, -15}, {0.5f, 0.5f, 0.5f, 1}),
    // Right at the wall, hard and soft.
    square({2, 3, -9.9f}, {0.5f, 0.5f, 0.5f, 1}),
    square({5, 3, -9.9f}, {0.5f, 0.5f, 0.5f, 1}, 0, 2),
  };
  Scene scene{
    .camera = {.field_of_view = 1},
    .instances = std::span(&wall, 1),
    .particles = particles,
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  // Where a place in the world shows up.
  auto at = [&](Vec3 p, u32 channel) {
    auto reach = -p.z * 2 * std::tan(0.5f);
    return picture.at(0.5f + p.x / reach, 0.5f - p.y / reach, channel);
  };
  CHECK(at({-2, 0, -5}, 1) > at({-2, 0, -5}, 0) + 40);
  CHECK(at({-2, 0, -5}, 0) > 40);
  CHECK(at({0, 0, -5}, 0) > 60);
  CHECK(at({0, 0, -5}, 2) > 60);
  CHECK(at({0, 6, -15}, 0) == 0);
  CHECK(at({2, 3, -9.9f}, 0) > 150);
  CHECK(at({5, 3, -9.9f}, 0) < 80);
  studio.device->destroy(*map);
}

TEST_CASE("emitters place particles by time alone")
{
  Studio studio;
  // One each second, which rises by two metres each second.
  Emitter emitter{
    .position = {0, -3, -10},
    .spread = 0,
    .speed = 2,
    .variety = 0,
    .rate = 1,
    .life = 2.9f,
    .time = 2,
    .start_size = 0.5f,
    .end_size = 0.5f,
    .start_color = {1, 0, 0, 1},
    .end_color = {1, 0, 0, 1},
    .softness = 0,
  };
  Scene scene{
    .camera = {.field_of_view = 1},
    .emitters = std::span(&emitter, 1),
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  Picture picture;
  auto there = [&](f32 x, f32 y) {
    auto reach = 20 * std::tan(0.5f);
    return picture.at(0.5f + x / reach, 0.5f - y / reach, 0) > 100;
  };
  picture = studio.draw(scene);
  CHECK(there(0, -3));
  CHECK_FALSE(there(0, -2));
  CHECK(there(0, -1));
  CHECK(there(0, 1));
  CHECK_FALSE(there(0, 3));
  auto again = studio.draw(scene);
  CHECK(again.pixels == picture.pixels);
  // Long after, they are where they were, but for the oldest one, which has an age of two again.
  emitter.time = 1000002;
  picture = studio.draw(scene);
  CHECK(there(0, -3));
  CHECK(there(0, 1));
  CHECK_FALSE(there(0, 3));

  // Each falls back to where it began after two seconds, and the emitter left them behind.
  emitter.time = 2;
  emitter.acceleration = {0, -2, 0};
  emitter.velocity = {1, 0, 0};
  picture = studio.draw(scene);
  CHECK(there(0, -3));
  CHECK(there(0, -2));
  CHECK_FALSE(there(-1, -2));
  emitter.speed = 0;
  emitter.acceleration = {};
  picture = studio.draw(scene);
  CHECK(there(0, -3));

  // The air stops them, and only the first one was ever let out.
  emitter.velocity = {};
  emitter.speed = 2;
  emitter.drag = 100;
  emitter.wind = {1, 0, 0};
  emitter.duration = 1;
  picture = studio.draw(scene);
  CHECK(there(2, -3));
  CHECK_FALSE(there(1, -3));
  CHECK_FALSE(there(0, -3));
  emitter.time = 5;
  picture = studio.draw(scene);
  CHECK_FALSE(there(2, -3));
  CHECK_FALSE(there(5, -3));
}

TEST_CASE("clouds cover a part of the sky and drift")
{
  Studio studio;
  Scene scene{
    .camera = {.rotation = look_at({}, {0, 1, -1}), .field_of_view = 1.2f},
    .sun = {.direction = normalize({0.3f, 1, 0.2f}), .intensity = 3},
    .sky = {{0.1f, 0.2f, 0.6f}, {0.1f, 0.2f, 0.6f}, {0.1f, 0.2f, 0.6f}},
  };
  auto clear = studio.draw(scene);
  auto settle = [&] {
    scene.cut = true;
    studio.draw(scene);
    scene.cut = false;
    Picture picture;
    for (u32 i = 0; i < 30; ++i) {
      picture = studio.draw(scene);
    }
    return picture;
  };
  auto covered = [&](const Picture &picture) {
    u32 count = 0;
    for (std::size_t i = 0; i < picture.pixels.size(); ++i) {
      bool other = false;
      for (u32 shift : {0u, 8u, 16u}) {
        auto now = static_cast<i32>(picture.pixels[i] >> shift & 255);
        other |= std::abs(now - static_cast<i32>(clear.pixels[i] >> shift & 255)) > 8;
      }
      count += other;
    }
    return static_cast<f32>(count) / static_cast<f32>(picture.pixels.size());
  };
  f32 last = -1;
  for (auto cover : {0.0f, 0.3f, 0.5f, 0.7f, 1.0f}) {
    scene.clouds.cover = cover;
    auto amount = covered(settle());
    CHECK(amount >= last);
    last = amount;
  }
  CHECK(last > 0.95f);

  scene.clouds.cover = 0.5f;
  auto here = settle();
  scene.clouds.offset = {3000, 0, 0};
  auto there = settle();
  u64 moved = 0;
  u64 flicker = 0;
  auto next = studio.draw(scene);
  for (std::size_t i = 0; i < here.pixels.size(); ++i) {
    auto red = [&](const Picture &picture) {
      return static_cast<i32>(picture.pixels[i] & 255);
    };
    moved += static_cast<u64>(std::abs(red(here) - red(there)));
    flicker += static_cast<u64>(std::abs(red(next) - red(there)));
  }
  CHECK(moved > here.pixels.size() * 10);
  CHECK(flicker < here.pixels.size());

  // Nothing of them is below the horizon.
  scene.camera.rotation = look_at({}, {0, -1, -1});
  CHECK(studio.draw(scene).at(0.5f, 0.5f, 0) == clear.at(0.5f, 0.5f, 0));
}

TEST_CASE("a smaller picture grows into nearly the same as a full one")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  Studio studio(options);
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.5f, 0.5f, 0.5f}});
  // Thin slanted bars, about three pixels wide.
  std::vector<Instance> bars;
  for (u32 i = 0; i < 16; ++i) {
    auto x = static_cast<f32>(i) * 0.5f - 4;
    bars.push_back({studio.cube, glow, transform({x, 0, -8}, rotation({0, 0, 1}, 0.2f), {0.05f, 3, 0.05f})});
  }
  Scene scene{.instances = bars, .sun = {.intensity = 0}, .sky = {black, black, black}};
  auto settle = [&](f32 scale) {
    scene.render_scale = scale;
    scene.cut = true;
    std::pair<Picture, Picture> out;
    out.first = studio.draw(scene);
    scene.cut = false;
    for (u32 i = 0; i < 96; ++i) {
      out.second = studio.draw(scene);
    }
    return out;
  };
  auto full = settle(1).second;
  auto [rough, grown] = settle(0.5f);
  auto difference = [&](const Picture &picture) {
    f64 sum = 0;
    for (std::size_t i = 0; i < full.pixels.size(); ++i) {
      sum += std::abs(static_cast<f64>(picture.pixels[i] & 255) - static_cast<f64>(full.pixels[i] & 255));
    }
    return sum / static_cast<f64>(full.pixels.size());
  };
  CAPTURE(difference(rough));
  CAPTURE(difference(grown));
  CHECK(difference(grown) < difference(rough) * 0.5);
}

TEST_CASE("another upscaler can finish the picture")
{
  struct Swap {
    Studio *studio = nullptr;
    Pipeline pipeline;
    std::vector<UpscaleInput> seen;
  };

  Swap swap;
  auto options = Studio::plain;
  options.antialiasing = true;
  options.upscaler = {
    .record =
      [](void *context, ComputePass &pass, const UpscaleInput &input) {
        auto &swap = *static_cast<Swap *>(context);
        auto &device = swap.studio->device;
        swap.seen.push_back(input);
        pass.bind(swap.pipeline);

        struct {
          u32 source;
          u32 motion;
          u32 depth;
          u32 target;
          Vec2 size;
        } constants{
          device->sampled(input.light),
          device->sampled(input.motion),
          device->sampled(input.depth),
          device->storage(input.output),
          {static_cast<f32>(input.output_width), static_cast<f32>(input.output_height)},
        };

        pass.constants(constants);
        pass.dispatch((input.output_width + 7) / 8, (input.output_height + 7) / 8);
      },
    .context = &swap,
  };
  Studio studio(options);
  swap.studio = &studio;
  swap.pipeline = studio.device.compute("SwapCS");
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.5f, 0, 0}});
  Instance instance{studio.cube, glow, transform({0, 0, -6})};
  Scene scene{
    .camera = {.field_of_view = 1},
    .instances = std::span(&instance, 1),
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
    .render_scale = 0.5f,
  };
  auto picture = studio.draw(scene);
  CHECK(picture.at(0.5f, 0.5f, 0) < 20);
  CHECK(picture.at(0.5f, 0.5f, 1) < 20);
  CHECK(picture.at(0.5f, 0.5f, 2) > 150);
  CHECK(picture.at(0.1f, 0.5f, 2) == 0);
  // It moved half a metre to the left, which is about 0.09 of the picture at this distance.
  instance.transform = transform({-0.5f, 0, -6});
  instance.last_transform = transform({0, 0, -6});
  picture = studio.draw(scene);
  CHECK(picture.at(0.45f, 0.5f, 1) > 150);
  scene.cut = true;
  studio.draw(scene);

  REQUIRE(swap.seen.size() == 3);
  if (swap.seen.size() == 3) {
    CHECK(swap.seen[0].width == side / 2);
    CHECK(swap.seen[0].output_height == side);
    CHECK(swap.seen[0].reset);
    CHECK_FALSE(swap.seen[1].reset);
    CHECK(swap.seen[2].reset);
    CHECK(swap.seen[0].output != swap.seen[1].output);
    for (auto &input : swap.seen) {
      CHECK(std::abs(input.jitter.x) <= 0.5f);
      CHECK(std::abs(input.jitter.y) <= 0.5f);
    }
  }
}

TEST_CASE("the scaler finds a size that fits the time")
{
  ResolutionScaler scaler(10, 0.5f, 1);
  // Two milliseconds that do not depend on the size, and more that do.
  auto run = [&](f64 cost) {
    for (u32 i = 0; i < 300; ++i) {
      scaler.update(2 + cost * scaler.scale() * scaler.scale());
    }
    return 2 + cost * scaler.scale() * scaler.scale();
  };
  auto time = run(16);
  CHECK(time < 10);
  CHECK(time > 7.5);
  auto settled = scaler.scale();
  scaler.update(time);
  CHECK(scaler.scale() == settled);
  CHECK(run(4) < 10);
  CHECK(scaler.scale() == 1);
  run(100);
  CHECK(scaler.scale() == 0.5f);
}

TEST_CASE("a product of rotations turns by the second one first")
{
  auto first = rotation({0, 1, 0}, 0.7f);
  auto then = rotation({1, 0, 0}, -1.2f);
  Vec3 start{0.3f, -2, 5};
  auto steps = rotate(then, rotate(first, start));
  CHECK(length(rotate(then * first, start) - steps) < 1e-4f);
  CHECK(length(rotate(first * then, start) - steps) > 1);
}

/// Red towards positive x and blue towards negative x, or the same light everywhere.
Environment two_colors(Studio &studio, Vec3 right, Vec3 left)
{
  std::vector<Vec3> pixels;
  for (u32 i = 0; i < 64 * 32; ++i) {
    pixels.push_back(i % 64 < 32 ? left : right);
  }
  auto made = studio.renderer().create_environment({.pixels = pixels, .width = 64, .height = 32, .size = 32});
  CHECK(made);
  return made.value_or(Environment{});
}

TEST_CASE("an environment fills the sky, lights surfaces and shows up in mirrors")
{
  Studio studio;
  auto mirror = studio.material({.color = {1, 1, 1, 1}, .roughness = 0.05f, .metalness = 1});
  auto environment = two_colors(studio, {0.6f, 0, 0}, {0, 0, 0.6f});
  // Seen from the front, one side of each box faces left and the other right.
  auto turn = rotation({0, 1, 0}, 0.7853982f);
  Instance instances[] = {
    {studio.cube, mirror, transform({0, 1.5f, -10}, turn)},
    {studio.cube, studio.white, transform({0, -1.5f, -10}, turn)},
  };
  Scene scene{
    .camera = {.field_of_view = 1},
    .instances = instances,
    .sun = {.intensity = 0, .shadows = false},
    .sky = {.environment = environment},
  };
  auto check = [&](u32 right, u32 left) {
    auto picture = studio.draw(scene);
    // The sky, the mirror, and the rough box, which gets a little from everywhere.
    for (auto [x, y, least] : {std::array{0.4f, 0.5f, 120.0f}, {0.05f, 0.363f, 120.0f}, {0.05f, 0.637f, 20.0f}}) {
      CAPTURE(x);
      CAPTURE(y);
      CHECK(static_cast<f32>(picture.at(0.5f + x, y, right)) > static_cast<f32>(picture.at(0.5f + x, y, left)) + least);
      CHECK(static_cast<f32>(picture.at(0.5f - x, y, left)) > static_cast<f32>(picture.at(0.5f - x, y, right)) + least);
    }
  };
  check(0, 2);
  scene.sky.environment_turn = 3.1415927f;
  check(2, 0);

  // Even light makes a rough white surface look like the sky behind it.
  auto even = two_colors(studio, {0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f});
  auto paper = studio.material({.color = {1, 1, 1, 1}, .roughness = 1});
  instances[1].material = paper;
  scene.sky = {.environment = even};
  auto picture = studio.draw(scene);
  CHECK(std::abs(picture.at(0.55f, 0.637f, 1) - picture.at(0.9f, 0.5f, 1)) <= 8);
  CHECK(std::abs(picture.at(0.55f, 0.363f, 1) - picture.at(0.9f, 0.5f, 1)) <= 8);

  // A frame may still use it.
  studio.renderer().destroy(environment);
  studio.renderer().destroy(even);
  std::array<Vec3, 3> few{};
  CHECK(
    studio.renderer().create_environment({.pixels = few, .width = 2, .height = 2}).error() == Errc::invalid_argument);
}

namespace {

/// The colour of a picture where a place in the world appears.
i32 shown(const Picture &picture, const detail::CameraView &camera, Vec3 p, u32 channel)
{
  auto &m = camera.view_projection;
  auto sum = [&](f32 Vec4::*part) {
    return m[0].*part * p.x + m[1].*part * p.y + m[2].*part * p.z + m[3].*part;
  };
  auto w = sum(&Vec4::w);
  return picture.at(sum(&Vec4::x) / w * 0.5f + 0.5f, 0.5f - sum(&Vec4::y) / w * 0.5f, channel);
}

} // namespace

TEST_CASE("smooth floors mirror what the picture shows")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  auto draw = [&](bool reflections, f32 roughness) {
    options.screen_reflections = reflections;
    Studio studio(options);
    auto floor = studio.material({.color = {0.9f, 0.9f, 0.9f, 1}, .roughness = roughness, .metalness = 1});
    auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.6f, 0, 0}});
    Instance instances[] = {
      {studio.cube, floor, transform({0, -1, -10}, {}, {20, 1, 20})},
      {studio.cube, glow, transform({0, 2, -12})},
    };
    Scene scene{
      .camera = {.position = {0, 2, 0}, .field_of_view = 1},
      .instances = instances,
      .sun = {.intensity = 0, .shadows = false},
      .sky = {black, black, black},
    };
    Picture picture;
    for (u32 i = 0; i < 12; ++i) {
      picture = studio.draw(scene);
    }
    return picture;
  };
  // The box stands from 1 to 3 metres, and its mirror image as far below the floor. At 11 metres one is 0.083 high.
  auto with = draw(true, 0.05f);
  auto mirrored = 0.5f + 4 * 0.0832f;
  CHECK(with.at(0.5f, 0.5f, 0) > 120);
  CHECK(with.at(0.5f, mirrored, 0) > 100);
  CHECK(with.at(0.3f, mirrored, 0) < 20);
  CHECK(with.at(0.5f, 0.5f + 2 * 0.0832f, 0) < 30);
  CHECK(draw(false, 0.05f).at(0.5f, mirrored, 0) < 20);
  CHECK(draw(true, 0.9f).at(0.5f, mirrored, 0) < 20);
}

TEST_CASE("rays mirror what the picture does not show")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  for (bool rays : {false, true}) {
    CAPTURE(rays);
    options.ray_traced_reflections = rays;
    Studio studio(options);
    if (!studio.device->capabilities().inline_ray_tracing) {
      return;
    }
    auto floor = studio.material({.color = {0.9f, 0.9f, 0.9f, 1}, .roughness = 0.05f, .metalness = 1});
    auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.6f, 0, 0}});
    auto green = studio.material({.color = {0.05f, 0.8f, 0.05f, 1}, .roughness = 1});
    Instance instances[] = {
      {studio.cube, floor, transform({0, -1, -10}, {}, {20, 1, 20})},
      {studio.cube, glow, transform({0, 3, -6}, {}, {0.5f, 0.5f, 0.5f})},
    };
    // The camera looks down, and only the mirror image of the box is in the picture.
    Scene scene{
      .camera = {.position = {0, 2, 0}, .rotation = look_at({0, 2, 0}, {0, 0, -4}), .field_of_view = 1},
      .instances = instances,
      .sun = {.intensity = 0, .shadows = false},
      .sky = {black, black, black},
    };
    auto camera = detail::camera_view(scene.camera, 1);
    auto settle = [&] {
      Picture picture;
      for (u32 i = 0; i < 12; ++i) {
        picture = studio.draw(scene);
      }
      return picture;
    };
    // Below the floor as far as the front of the box is above it.
    Vec3 image{0, -3.2f, -5.5f};
    Vec3 beside{2, -3, -6};
    auto picture = settle();
    CHECK((shown(picture, camera, image, 0) > 100) == rays);
    CHECK(shown(picture, camera, beside, 0) < 20);

    // The sun shines at the box from behind the camera.
    instances[1].material = green;
    scene.sun = {.direction = {0, 0.3f, 1}, .color = {1, 1, 1}, .intensity = 4, .shadows = false};
    picture = settle();
    CHECK((shown(picture, camera, image, 1) > 100) == rays);
    CHECK(shown(picture, camera, image, 0) < 60);
    scene.sun.intensity = 0;
    scene.sky = {{0.3f, 0.3f, 0.3f}, {0.3f, 0.3f, 0.3f}, {0, 0, 0}};
    picture = settle();
    CHECK(shown(picture, camera, beside, 0) > 100);
    CHECK((shown(picture, camera, image, 0) < 40) == rays);

    // So does a lamp.
    Light lamp{.position = {0, 3, -3}, .range = 20, .intensity = 10};
    scene.lights = std::span(&lamp, 1);
    scene.sky = {black, black, black};
    picture = settle();
    CHECK((shown(picture, camera, image, 1) > 60) == rays);
  }
}

TEST_CASE("bounced light settles without antialiasing or reflections")
{
  for (bool antialiasing : {false, true}) {
    CAPTURE(antialiasing);
    auto options = Studio::plain;
    options.antialiasing = antialiasing;
    options.screen_reflections = false;
    options.ray_traced_light = true;
    Studio studio(options);
    if (!studio.device->capabilities().inline_ray_tracing) {
      return;
    }
    Instance instances[] = {
      {studio.cube, studio.white, transform({0, -2, -10}, {}, {8, 1, 8})},
      {studio.cube, studio.white, transform({3, 1, -10}, {}, {0.2f, 2, 4})},
    };
    Scene scene{
      .camera = {.position = {-3, 5, -2}, .rotation = look_at({-3, 5, -2}, {1, -1, -10}), .field_of_view = 1},
      .instances = instances,
      .sun = {.direction = {-1, 0, 0}, .color = {1, 1, 1}, .intensity = 4, .shadows = false},
      .sky = {black, black, black},
    };
    for (u32 i = 0; i < 30; ++i) {
      studio.draw(scene);
    }
    auto one = studio.draw(scene);
    auto two = studio.draw(scene);
    i32 apart = 0;
    for (u32 i = 0; i < 400; ++i) {
      auto x = static_cast<f32>(i % 20) / 20 + 0.02f;
      auto y = static_cast<f32>(i / 20) / 20 + 0.02f;
      apart += std::abs(one.at(x, y, 0) - two.at(x, y, 0));
    }
    // Less than one step on average.
    CHECK(apart < 400);
  }
}

TEST_CASE("rays carry light from surface to surface and into the shade")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  options.ray_traced_light = true;
  Studio studio(options);
  if (!studio.device->capabilities().inline_ray_tracing) {
    return;
  }
  auto red = studio.material({.color = {0.9f, 0.05f, 0.05f, 1}, .roughness = 1});
  auto lamp = studio.material({.color = {0, 0, 0, 1}, .emission = {0, 0, 3}});
  std::vector<Instance> instances{
    {studio.cube, studio.white, transform({0, -2, -10}, {}, {8, 1, 8})},
    {studio.cube, red, transform({3, 1, -10}, {}, {0.2f, 2, 4})},
  };
  // The sun shines along the floor, and only the wall gets any.
  Scene scene{
    .camera = {.position = {-3, 5, -2}, .rotation = look_at({-3, 5, -2}, {1, -1, -10}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = {-1, 0, 0}, .color = {1, 1, 1}, .intensity = 4, .shadows = false},
    .sky = {black, black, black},
  };
  auto camera = detail::camera_view(scene.camera, 1);
  auto settle = [&] {
    Picture picture;
    for (u32 i = 0; i < 40; ++i) {
      picture = studio.draw(scene);
    }
    return picture;
  };
  auto at = [&](const Picture &picture, Vec3 p, u32 channel) {
    return shown(picture, camera, p, channel);
  };
  Vec3 near_wall{1.8f, -1, -10};
  Vec3 far_off{-4, -1, -12};
  auto picture = settle();
  CHECK(at(picture, near_wall, 0) > 60);
  CHECK(at(picture, near_wall, 0) > at(picture, near_wall, 1) + 30);
  CHECK(at(picture, near_wall, 0) > at(picture, far_off, 0) + 20);
  // Most rays from here miss the wall, and what the few others bring must not get lost. It is 0.019 of full light.
  CHECK(picture.at(0.07f, 0.42f, 0) >= 20);
  // The border has no neighbours on one side, and must look like the rows next to it.
  CHECK(std::abs(picture.at(0.5f, 0.999f, 0) - picture.at(0.5f, 0.98f, 0)) < 8);

  // Glowing surfaces light others, and stop when they are gone.
  instances.push_back({studio.cube, lamp, transform({-4, 0, -12}, {}, {0.5f, 0.5f, 0.5f})});
  scene.instances = instances;
  scene.sun.intensity = 0;
  picture = settle();
  CHECK(at(picture, {-3, -1, -11}, 2) > 60);
  CHECK(at(picture, {-3, -1, -11}, 2) > at(picture, {-3, -1, -11}, 0) + 50);
  instances.pop_back();
  scene.instances = instances;
  scene.cut = true;
  studio.draw(scene);
  scene.cut = false;
  CHECK(at(settle(), {-3, -1, -11}, 2) < 20);

  // Under a roof there is less light from the sky than outside.
  instances[1] = {studio.cube, studio.white, transform({2.5f, 0.5f, -10}, {}, {2.5f, 0.2f, 4})};
  scene.sky = {{0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}};
  scene.camera = {.position = {-6, 1, -10}, .rotation = look_at({-6, 1, -10}, {0, -1, -10}), .field_of_view = 1};
  camera = detail::camera_view(scene.camera, 1);
  picture = settle();
  CHECK(at(picture, {-2, -1, -10}, 1) > 110);
  CHECK(at(picture, {2.5f, -1, -10}, 1) < at(picture, {-2, -1, -10}, 1) * 0.8f);
  CHECK(at(picture, {2.5f, -1, -10}, 1) > 10);
}

TEST_CASE("materials follow textures of which more and more arrives")
{
  auto options = Studio::plain;
  options.measure_detail = true;
  Studio studio(options);
  auto &device = *studio.device;
  if (!device.capabilities().sparse_textures) {
    return;
  }
  auto texture = device.create_texture({.width = 1024, .height = 1024, .mips = 0, .sparse = true});
  REQUIRE(texture);
  if (!texture) {
    return;
  }
  // Red is the finest level, and green the next one.
  auto fill = [&](u32 mip, u32 color) {
    auto layout = device.sparse_layout(*texture);
    auto size = 1024u >> mip;
    TileRegion region{
      .mip = mip,
      .width = (size + layout.tile_width - 1) / layout.tile_width,
      .height = (size + layout.tile_height - 1) / layout.tile_height,
    };
    CHECK(device.map_tiles(*texture, std::span(&region, 1)));
    std::vector<u32> texels(u64{size} * size, color);
    CHECK(device.upload(*texture, std::as_bytes(std::span(texels)), {.mip = mip}));
  };
  fill(1, 0xff00ff00);
  device.show_from(*texture, 1);
  auto painted = studio.material({.color = {0, 0, 0, 1}, .emission = {1, 1, 1}, .emission_map = *texture});
  auto unseen = studio.material({});
  Instance instance{studio.cube, painted};
  Scene scene{
    .camera = {.position = {0, 0, 1.3f}},
    .instances = std::span(&instance, 1),
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  // The sun adds a little gloss to every color.
  CHECK(picture.at(0.5f, 0.5f, 0) < 50);
  CHECK(picture.at(0.5f, 0.5f, 1) > 100);
  fill(0, 0xff0000ff);
  CHECK(studio.draw(scene).at(0.5f, 0.5f, 1) > 100);
  device.show_from(*texture, 0);
  // From so near that the finest level counts.
  scene.camera.position.z = 1.1f;
  picture = studio.draw(scene);
  CHECK(picture.at(0.5f, 0.5f, 0) > 100);
  CHECK(picture.at(0.5f, 0.5f, 1) < 50);

  // A pixel covers so much of the face, which is 2 wide.
  for (f32 distance : {0.1f, 0.5f, 2.0f}) {
    scene.camera.position.z = 1 + distance;
    f32 texels = 0;
    for (u32 i = 0; i < 100; ++i) {
      studio.draw(scene);
      texels = studio.renderer().texels(painted);
    }
    auto expected = 2 / pixel_size(scene.camera, distance, side);
    CHECK(texels > expected * 0.9f);
    CHECK(texels < expected * 1.15f);
  }
  CHECK(studio.renderer().texels(unseen) == 0);
  CHECK(studio.renderer().texels(studio.white) == 0);
  device.destroy(*texture);
}

namespace {

/// Makes balls. Version 0 has the most triangles.
struct Balls {
  std::atomic<u32> loads = 0;
  /// A version that cannot be loaded.
  u32 broken = 100;

  static Result<Mesh> load(void *context, Renderer &renderer, u64 name, u32 version)
  {
    auto &self = *static_cast<Balls *>(context);
    ++self.loads;
    if (version == self.broken) {
      return fail(Errc::io_error);
    }
    auto shape = ball(64u >> version, 128u >> version);
    for (auto &vertex : shape.vertices) {
      vertex.position = vertex.position * static_cast<f32>(name);
    }
    return renderer.create_mesh({.vertices = shape.vertices, .indices = shape.indices});
  }

  MeshLoader loader()
  {
    return {load, this};
  }
};

/// Until nothing loads any more.
void settle(MeshStreamer &meshes, std::span<const StreamedMesh> wanted, f32 error)
{
  for (u32 i = 0; i < 2000; ++i) {
    for (auto mesh : wanted) {
      meshes.want(mesh, error);
    }
    meshes.update();
    if (i > 8 && !meshes.stats().loading) {
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK_MESSAGE(false, "The meshes never finished to load");
}

} // namespace

TEST_CASE("meshes get finer and coarser as they are wanted")
{
  Studio studio;
  ThreadPool pool(3);
  Balls balls;
  for (auto workers : {Workers{}, pool.workers()}) {
    MeshStreamer meshes(studio.renderer(), balls.loader(), {.patience = 5, .workers = workers});
    CHECK_FALSE(meshes.add({.name = 1}));
    CHECK_FALSE(meshes.add({.name = 1, .errors = {1, 0}}));
    auto added = meshes.add({.name = 1, .errors = {0, 0.01f, 0.05f, 0.2f}});
    REQUIRE(added);
    if (!added) {
      return;
    }
    auto coarse = meshes.mesh(*added);
    auto bytes = studio.renderer().memory(coarse);
    CHECK(meshes.stats().used == bytes);
    settle(meshes, std::span(&*added, 1), 0.02f);
    auto middle = meshes.mesh(*added);
    CHECK(studio.renderer().memory(middle) > bytes * 8);
    settle(meshes, std::span(&*added, 1), 0);
    auto fine = meshes.mesh(*added);
    CHECK(studio.renderer().memory(fine) > bytes * 32);
    CHECK(meshes.stats().waiting == 0);

    // What is not wanted any more shows its coarsest version, which was there all the time.
    for (u32 i = 0; i < 8; ++i) {
      meshes.update();
    }
    CHECK(meshes.mesh(*added) == coarse);
    // There is enough room, so nothing has to be loaded again.
    auto loads = balls.loads.load();
    settle(meshes, std::span(&*added, 1), 0);
    CHECK(meshes.mesh(*added) == fine);
    CHECK(balls.loads == loads);

    // Scenes may go on naming a mesh for a few updates.
    meshes.remove(*added);
    Instance instance{fine, studio.white};
    for (u32 i = 0; i < 4; ++i) {
      meshes.update();
      studio.draw({.camera = {.position = {0, 0, 4}}, .instances = std::span(&instance, 1)});
      CHECK(studio.renderer().stats().visible == 1);
    }
    meshes.update();
    CHECK(meshes.stats().used == 0);
    CHECK(meshes.stats().meshes == 0);
    auto again = meshes.add({.name = 2, .errors = {0, 1}});
    REQUIRE(again);
    CHECK(*again != *added);
  }
}

TEST_CASE("meshes share the memory there is")
{
  Studio studio;
  ThreadPool pool(3);
  Balls balls;
  auto one = Balls::load(&balls, studio.renderer(), 1, 0);
  REQUIRE(one);
  if (!one) {
    return;
  }
  auto size = studio.renderer().memory(*one);
  // Room for three of ten.
  auto budget = size * 7 / 2;
  MeshStreamer meshes(studio.renderer(), balls.loader(), {.budget = budget, .patience = 2, .workers = pool.workers()});
  std::vector<StreamedMesh> names;
  for (u32 i = 0; i < 10; ++i) {
    auto added = meshes.add({.name = i + 1, .errors = {0, 0.01f, 0.05f, 0.2f}});
    REQUIRE(added);
    names.push_back(added.value_or(StreamedMesh{}));
  }
  auto fine = [&](StreamedMesh mesh) {
    return studio.renderer().memory(meshes.mesh(mesh)) == size;
  };
  for (u32 first = 0; first < 10; first += 2) {
    auto pair = std::span(names).subspan(first, 2);
    settle(meshes, pair, 0);
    CHECK(fine(pair[0]));
    CHECK(fine(pair[1]));
    CHECK(meshes.stats().used <= budget);
  }
  // All at once do not fit, and get what there is room for.
  settle(meshes, names, 0);
  CHECK(meshes.stats().used <= budget);
  CHECK(meshes.stats().waiting >= 7);
  CHECK(std::ranges::count_if(names, fine) >= 1);

  // A version that cannot be loaded is not tried again, and the next one takes its place.
  balls.broken = 0;
  auto added = meshes.add({.name = 20, .errors = {0, 0.01f, 0.05f, 0.2f}});
  REQUIRE(added);
  if (!added) {
    return;
  }
  settle(meshes, std::span(&*added, 1), 0);
  auto loads = balls.loads.load();
  settle(meshes, std::span(&*added, 1), 0);
  CHECK(balls.loads == loads);
  CHECK(meshes.stats().failed == 1);
  auto bytes = studio.renderer().memory(meshes.mesh(*added));
  CHECK(bytes > size / 5);
  CHECK(bytes < size / 3);
  balls.broken = 3;
  CHECK(meshes.add({.name = 21, .errors = {0, 0.01f, 0.05f, 0.2f}}).error() == Errc::io_error);

  // Going away in the middle of it all.
  for (auto name : names) {
    meshes.want(name, 0.01f);
  }
  meshes.update();
  meshes.remove(names[0]);
}

TEST_CASE("height maps carve surfaces that nobody drew")
{
  Studio studio;
  constexpr u32 size = 64;
  auto texture = [&](auto &&color) {
    std::vector<u32> texels;
    for (u32 i = 0; i < size * size; ++i) {
      texels.push_back(color(i % size, i / size));
    }
    return studio.texture(size, size, texels);
  };
  auto flat = [&](u32 value) {
    return texture([&](u32, u32) {
      return rgba(value, value, value);
    });
  };
  // A cross of green lines on black.
  auto lines = texture([](u32 x, u32 y) {
    bool line = (x >= 44 && x < 48) || (y >= 16 && y < 20);
    return line ? rgba(0, 255, 0) : rgba(0, 0, 0);
  });
  MaterialDesc desc{.color = {0, 0, 0, 1}, .emission = {1, 1, 1}, .emission_map = lines};
  auto material = studio.material(desc);
  // The camera looks at the front of a box from the side and from above.
  Instance instance{studio.cube, material, transform({0, 0, -5})};
  Vec3 eye{2.5f, 1.8f, -1.5f};
  Scene scene{
    .camera = {.position = eye, .rotation = look_at(eye, {0, 0, -4}), .field_of_view = 0.8f},
    .instances = std::span(&instance, 1),
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  auto camera = detail::camera_view(scene.camera, 1);
  // Places on the lines, away from where they cross, as far behind the front of the box as given.
  auto upright = [](f32 depth) {
    return Vec3{46.0f / size * 2 - 1, -0.1f, -4 - depth};
  };
  auto level = [](f32 depth) {
    return Vec3{-0.1f, 1 - 18.0f / size * 2, -4 - depth};
  };
  // The texture is two metres wide, so its bottom lies 0.3 metres deep.
  constexpr f32 height = 0.15f;
  constexpr f32 bottom = height * 2;
  auto plain = studio.draw(scene);
  CHECK(shown(plain, camera, upright(0), 1) > 200);
  CHECK(shown(plain, camera, level(0), 1) > 200);
  CHECK(shown(plain, camera, upright(bottom), 1) < 60);
  CHECK(shown(plain, camera, level(bottom), 1) < 60);

  desc.height = height;
  desc.height_map = flat(0);
  studio.renderer().update(material, desc);
  auto deep = studio.draw(scene);
  CHECK(shown(deep, camera, upright(bottom), 1) > 200);
  CHECK(shown(deep, camera, level(bottom), 1) > 200);
  CHECK(shown(deep, camera, upright(0), 1) < 60);
  CHECK(shown(deep, camera, level(0), 1) < 60);

  desc.height_map = flat(128);
  studio.renderer().update(material, desc);
  CHECK(shown(studio.draw(scene), camera, upright(bottom / 2), 1) > 200);

  // White is level with the surface.
  desc.height_map = flat(255);
  studio.renderer().update(material, desc);
  auto white = studio.draw(scene);
  u32 changed = 0;
  for (std::size_t i = 0; i < plain.pixels.size(); ++i) {
    changed += std::abs(static_cast<i32>(plain.pixels[i] >> 8 & 255) - static_cast<i32>(white.pixels[i] >> 8 & 255)) >
      40;
  }
  CHECK(changed < plain.pixels.size() / 200);

  // A ditch down the middle. Light from the side leaves the near part of it in the dark.
  auto ditch = texture([](u32 x, u32) {
    return x >= 20 && x < 44 ? rgba(0, 0, 0) : rgba(255, 255, 255);
  });
  studio.renderer().update(
    material,
    {.color = {0.8f, 0.8f, 0.8f, 1}, .roughness = 1, .height_map = ditch, .height = 0.1f});
  scene.camera = {.position = {0, 0, 0}, .field_of_view = 0.8f};
  camera = detail::camera_view(scene.camera, 1);
  auto at = [](u32 x) {
    return Vec3{(static_cast<f32>(x) + 0.5f) / size * 2 - 1, 0.03f, -4};
  };
  for (f32 side_of_sun : {-1.0f, 1.0f}) {
    CAPTURE(side_of_sun);
    scene.sun = {.direction = normalize({side_of_sun, 0, 1}), .intensity = 3, .shadows = false};
    auto picture = studio.draw(scene);
    auto left = shown(picture, camera, at(23), 1);
    auto right = shown(picture, camera, at(40), 1);
    CHECK((side_of_sun < 0 ? left : right) < 40);
    CHECK((side_of_sun < 0 ? right : left) > 120);
    CHECK(shown(picture, camera, at(10), 1) > 120);
    CHECK(shown(picture, camera, at(54), 1) > 120);
  }
}

TEST_CASE("clouds cast their shadows where they hide the sun")
{
  Studio studio;
  Instance ground{studio.cube, studio.white, {}};
  Scene scene{
    .instances = std::span(&ground, 1),
    .sun = {.direction = normalize({0.5f, 1, 0.3f}), .color = {1, 0, 0}, .intensity = 5, .shadows = false},
    .sky = {{0, 0, 0.5f}, {0, 0, 0.5f}, {0, 0, 0.5f}},
  };
  // What the sun gives to the ground at a place, and how red the sky is where the sun stands, which only clouds make
  // it.
  auto look = [&](Vec3 place) {
    ground.transform = transform(place + Vec3{0, -1, 0}, {}, {4, 1, 4});
    scene.cut = true;
    scene.camera = {.position = place + Vec3{0, 2, 0}, .rotation = look_at({0, 2, 0}, {0, 0, -0.1f})};
    auto sun_there = studio.draw(scene).at(0.5f, 0.5f, 0);
    scene.camera.rotation = look_at({}, scene.sun.direction);
    scene.camera.field_of_view = 0.05f;
    auto sky = studio.draw(scene);
    i32 red = 0;
    for (u32 i = 0; i < 64; ++i) {
      red += sky.at((static_cast<f32>(i % 8) + 0.5f) / 8, (static_cast<f32>(i / 8) + 0.5f) / 8, 0);
    }
    return std::pair{sun_there, red / 64};
  };
  auto clear = look({0, 50, 0});
  CHECK(clear.first > 150);
  CHECK(clear.second < 5);

  scene.clouds = {.cover = 0.5f};
  u32 dark = 0;
  u32 bright = 0;
  u32 wrong = 0;
  for (i32 i = 0; i < 24; ++i) {
    Vec3 place{static_cast<f32>(i % 6) * 2700 - 6000, static_cast<f32>(i % 5) * 200, static_cast<f32>(i) * 800 - 9000};
    CAPTURE(i);
    auto [sun_there, red] = look(place);
    bool shade = sun_there < clear.first / 4;
    bool open = sun_there > clear.first * 9 / 10;
    dark += shade;
    bright += open;
    wrong += (shade && red < 10) || (open && red > 60);
  }
  CHECK(dark >= 4);
  CHECK(bright >= 4);
  CHECK(wrong <= 1);

  // They end where they are told to, and clouds that fill the sky leave next to nothing.
  scene.clouds.cover = 1;
  CHECK(look({0, 50, 0}).first < 40);
  scene.clouds.shadows = 0;
  CHECK(std::abs(look({0, 50, 0}).first - clear.first) <= 1);

  // Far from the camera an average takes over, which is the same on every side.
  scene.clouds = {.cover = 0.6f};
  scene.sun.direction = {0, 1, 0};
  ground.transform = transform({0, -1, 0}, {}, {90000, 1, 90000});
  scene.camera = {.position = {0, 60000, 0}, .rotation = look_at({0, 60000, 0}, {0, 0, -1}), .field_of_view = 1.2f};
  scene.clouds.bottom = 70000;
  scene.clouds.top = 72000;
  auto far_off = studio.draw(scene);
  CHECK(far_off.at(0.03f, 0.5f, 0) > 5);
  CHECK(far_off.at(0.03f, 0.5f, 0) < clear.first);
  CHECK(std::abs(far_off.at(0.03f, 0.5f, 0) - far_off.at(0.97f, 0.5f, 0)) <= 1);
}

TEST_CASE("rays hit what joints move, and pass through holes")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  options.ray_traced_reflections = true;
  Studio studio(options);
  if (!studio.device->capabilities().inline_ray_tracing) {
    return;
  }
  auto shape = box();
  std::vector<SkinVertex> skin(shape.vertices.size());
  std::vector<MorphVertex> morphs(shape.vertices.size(), {.position = {0, 0, 0}});
  for (std::size_t i = 0; i < morphs.size(); ++i) {
    morphs[i].position.y = shape.vertices[i].position.y > 0 ? 4.0f : 0.0f;
  }
  auto figure = studio.mesh({.vertices = shape.vertices, .indices = shape.indices, .skin = skin, .morphs = morphs});
  auto floor = studio.material({.color = {0.9f, 0.9f, 0.9f, 1}, .roughness = 0.05f, .metalness = 1});
  auto glow = studio.material({.color = {0, 0, 0, 1}, .emission = {0.6f, 0, 0}});
  std::vector<Instance> instances{
    {studio.cube, floor, transform({0, -1, -10}, {}, {20, 1, 20})},
    {figure, glow, transform({0, 3, -6}, {}, {0.5f, 0.5f, 0.5f})},
  };
  // The camera looks down, and only mirror images are in the picture.
  Scene scene{
    .camera = {.position = {0, 2, 0}, .rotation = look_at({0, 2, 0}, {0, 0, -4}), .field_of_view = 1},
    .instances = instances,
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  auto camera = detail::camera_view(scene.camera, 1);
  auto settle = [&] {
    Picture picture;
    for (u32 i = 0; i < 12; ++i) {
      picture = studio.draw(scene);
    }
    return picture;
  };
  auto image = [](f32 x, f32 y = 3) {
    return Vec3{x, -y - 0.2f, -5.5f};
  };
  // In the pose that it was made in, and then two metres to the side.
  CHECK(shown(settle(), camera, image(0), 0) > 100);
  Transform joint = transform({4, 0, 0});
  Transform last = joint;
  instances[1].joints = std::span(&joint, 1);
  instances[1].last_joints = std::span(&last, 1);
  auto picture = settle();
  CHECK(shown(picture, camera, image(0), 0) < 20);
  CHECK(shown(picture, camera, image(2), 0) > 100);

  // It walks for longer than it takes until rays learn its shape from scratch, with a second one beside it.
  instances.push_back(instances[1]);
  auto other = transform({-4, 0, 0});
  instances[2].joints = std::span(&other, 1);
  instances[2].last_joints = {};
  scene.instances = instances;
  for (u32 i = 0; i < 90; ++i) {
    last = joint;
    joint = transform({4 - static_cast<f32>(i) * 4 / 89, 0, 0});
    picture = studio.draw(scene);
  }
  last = joint;
  picture = settle();
  CHECK(shown(picture, camera, image(0), 0) > 100);
  CHECK(shown(picture, camera, image(-2), 0) > 100);
  CHECK(shown(picture, camera, image(2), 0) < 20);

  // Morph targets do the same: two metres higher, where its lower half was not.
  f32 weight = 0;
  instances[1].morph_weights = std::span(&weight, 1);
  Vec3 above = image(0, 4.5f);
  CHECK(shown(settle(), camera, above, 0) < 20);
  weight = 1;
  CHECK(shown(settle(), camera, above, 0) > 100);

  // Gone is gone, and the mesh may go too.
  instances.resize(1);
  scene.instances = instances;
  studio.renderer().destroy(figure);
  CHECK(shown(settle(), camera, image(0), 0) < 20);

  // A box with holes in the left half of its texture.
  std::array<u32, 4> texels{rgba(255, 255, 255, 0), rgba(255, 255, 255), rgba(255, 255, 255, 0), rgba(255, 255, 255)};
  auto half = studio.texture(2, 2, texels);
  auto fence = studio.material(
    {.color = {0, 0, 0, 1}, .color_map = half, .emission = {0.6f, 0, 0}, .surface = Surface::cutout});
  instances.push_back({studio.cube, fence, transform({0, 3, -6}, {}, {1, 1, 0.01f})});
  scene.instances = instances;
  auto behind = [](f32 x) {
    return Vec3{x, -3, -6};
  };
  picture = settle();
  CHECK(shown(picture, camera, behind(0.75f), 0) > 100);
  CHECK(shown(picture, camera, behind(-0.75f), 0) < 20);

  // Light gets through holes as well. The sun shines from behind the camera at a box, past a wall.
  auto green = studio.material({.color = {0.05f, 0.8f, 0.05f, 1}, .roughness = 1});
  auto sieve = studio.material({.color = {1, 1, 1, 0}, .surface = Surface::cutout});
  instances[1] = {studio.cube, green, transform({0, 3, -6}, {}, {0.5f, 0.5f, 0.5f})};
  instances.push_back({studio.cube, sieve, transform({0, 6, 8}, {}, {6, 6, 0.1f})});
  scene.instances = instances;
  scene.sun = {.direction = {0, 0.3f, 1}, .intensity = 4, .shadows = false};
  CHECK(shown(settle(), camera, image(0), 1) > 100);
  instances[2].material = studio.white;
  CHECK(shown(settle(), camera, image(0), 1) < 40);
}

namespace {

/// Undo the srgb curve. Light of a single colour that is not too bright comes through tone mapping as it was.
f32 linear(i32 value)
{
  auto v = static_cast<f32>(value) / 255;
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

} // namespace

TEST_CASE("rays go through what is see-through, and mix its light in order")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  options.ray_traced_reflections = true;
  Studio studio(options);
  if (!studio.device->capabilities().inline_ray_tracing) {
    return;
  }
  auto floor = studio.material({.color = {0.9f, 0.9f, 0.9f, 1}, .roughness = 0.05f, .metalness = 1});
  auto lamp = studio.material({.color = {0, 0, 0, 1}, .emission = {0.6f, 0, 0}});
  MaterialDesc pane{.color = {0, 0, 0, 0.5f}, .surface = Surface::blended};
  auto dark = studio.material(pane);
  pane.two_sided = true;
  auto dark_inside = studio.material(pane);
  pane.two_sided = false;
  pane.emission = {0, 0.6f, 0};
  auto green = studio.material(pane);
  auto shape = box();
  std::vector<SkinVertex> skin(shape.vertices.size());
  auto figure = studio.mesh({.vertices = shape.vertices, .indices = shape.indices, .skin = skin});
  // The camera sees the lamp only in the floor, and panes stand between the two.
  auto stand = [](f32 z) {
    return transform({0, 2.5f, z}, {}, {1, 1.2f, 0.01f});
  };
  std::vector<Instance> instances{
    {studio.cube, floor, transform({0, -1, -10}, {}, {20, 1, 20})},
    {studio.cube, lamp, transform({0, 3, -6}, {}, {0.5f, 0.5f, 0.5f})},
  };
  Scene scene{
    .camera = {.position = {0, 2, 0}, .rotation = look_at({0, 2, 0}, {0, 0, -4}), .field_of_view = 1},
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
  };
  auto camera = detail::camera_view(scene.camera, 1);
  auto mirrored = [&](std::initializer_list<Instance> panes) {
    auto shown_now = instances;
    shown_now.insert(shown_now.end(), panes.begin(), panes.end());
    scene.instances = shown_now;
    scene.cut = true;
    Picture picture;
    for (u32 i = 0; i < 8; ++i) {
      picture = studio.draw(scene);
      scene.cut = false;
    }
    Vec3 place{0, -3, -5.5f};
    return std::array{linear(shown(picture, camera, place, 0)), linear(shown(picture, camera, place, 1))};
  };
  auto alone = mirrored({})[0];
  CHECK(alone > 0.3f);
  // A box shows only its front, unless its material shows both sides.
  CHECK(mirrored({{studio.cube, dark, stand(-5)}})[0] / alone == doctest::Approx(0.5).epsilon(0.05));
  CHECK(mirrored({{studio.cube, dark_inside, stand(-5)}})[0] / alone == doctest::Approx(0.25).epsilon(0.05));
  // What is behind the lamp does not count.
  CHECK(mirrored({{studio.cube, dark, stand(-7)}})[0] / alone == doctest::Approx(1).epsilon(0.02));
  for (bool green_first : {true, false}) {
    CAPTURE(green_first);
    auto both = mirrored(
      {{studio.cube, green_first ? green : dark, stand(-4.6f)}, {studio.cube, green_first ? dark : green, stand(-5)}});
    CHECK(both[0] / alone == doctest::Approx(0.25).epsilon(0.05));
    CHECK(both[1] / alone == doctest::Approx(green_first ? 0.5 : 0.25).epsilon(0.05));
  }
  // One that joints carry away.
  Transform joint = transform({8, 0, 0});
  Instance moved{figure, dark, stand(-5)};
  CHECK(mirrored({moved})[0] / alone == doctest::Approx(0.5).epsilon(0.05));
  moved.joints = std::span(&joint, 1);
  CHECK(mirrored({moved})[0] / alone == doctest::Approx(1).epsilon(0.02));
  // Seen in front of nothing but the sky.
  instances.pop_back();
  // The sun shines on the side that the mirror sees, and not on the back of the other one.
  pane.emission = {};
  pane.color = {0, 1, 0, 1};
  auto block = studio.material(pane);
  scene.sun = {.direction = {0, 0, 1}, .intensity = 1.5f, .shadows = false};
  auto thick = transform({0, 2.5f, -6}, {}, {1, 1.2f, 1});
  CHECK(mirrored({{studio.cube, block, thick}})[1] > 0.3f);
  scene.sun.direction = {0, 0, -1};
  CHECK(mirrored({{studio.cube, block, thick}})[1] < 0.02f);
  scene.sun.intensity = 0;
  CHECK(mirrored({{studio.cube, green, stand(-5)}})[1] / alone == doctest::Approx(0.5).epsilon(0.05));
  CHECK(mirrored({})[1] == 0);
}

TEST_CASE("the camera flies through clouds, which hide what is behind them")
{
  Studio studio;
  MaterialDesc desc{.color = {0, 0, 0, 1}, .roughness = 1, .emission = {0.6f, 0, 0}};
  auto solid = studio.material(desc);
  desc.surface = Surface::blended;
  auto see_through = studio.material(desc);
  Instance wall{studio.cube, solid};
  // Nothing lights the clouds, so they only take light away.
  Scene scene{
    .sun = {.intensity = 0, .shadows = false},
    .sky = {black, black, black},
    .clouds = {.cover = 1, .density = 0.01f},
  };
  auto settle = [&] {
    scene.cut = true;
    Picture picture;
    for (u32 i = 0; i < 6; ++i) {
      picture = studio.draw(scene);
      scene.cut = false;
    }
    return linear(picture.at(0.5f, 0.5f, 0));
  };
  enum class Kind {
    solid,
    blended,
    particle,
  };
  // A wall at a distance straight ahead.
  auto look = [&](Vec3 eye, Vec3 way, f32 distance, Kind kind = Kind::solid) {
    scene.camera = {.position = eye, .rotation = look_at({}, way), .field_of_view = 0.3f};
    auto place = eye + way * distance;
    auto size = distance * 0.3f;
    wall.material = kind == Kind::solid ? solid : see_through;
    wall.transform = transform(place + way * 0.1f, scene.camera.rotation, {size, size, 0.1f});
    Particle particle{.position = place, .size = size, .color = {0.6f, 0, 0, 1}};
    scene.instances = std::span(&wall, kind == Kind::particle ? 0 : 1);
    scene.particles = std::span(&particle, kind == Kind::particle ? 1 : 0);
    auto light = settle();
    scene.particles = {};
    return light;
  };
  Vec3 ahead{0, 0, -1};
  Vec3 down = normalize({0, -1, -0.01f});
  Vec3 up = normalize({0, 1, -0.01f});
  Vec3 among{0, 2200, 0};
  auto cover = scene.clouds.cover;
  scene.clouds.cover = 0;
  auto full = look(among, ahead, 100);
  scene.clouds.cover = cover;
  CHECK(full == doctest::Approx(0.6).epsilon(0.03));
  f32 last = full;
  for (f32 distance : {5.0f, 60.0f, 200.0f}) {
    CAPTURE(distance);
    auto light = look(among, ahead, distance);
    CHECK(light < last);
    last = light;
    // Thinner than the density at most, and everything see-through fades just as what is solid.
    CHECK(light > full * std::exp(-0.011f * distance) - 0.02f);
    CHECK(std::abs(look(among, ahead, distance, Kind::blended) - light) < 0.03f);
    CHECK(std::abs(look(among, ahead, distance, Kind::particle) - light) < 0.03f);
  }
  CHECK(last < 0.35f * full);
  CHECK(look(among, ahead, 2500) < 0.01f);

  // From above and below, only what is on the other side is hidden.
  Vec3 above{0, 5000, 0};
  Vec3 below{0, 10, 0};
  for (auto kind : {Kind::solid, Kind::blended, Kind::particle}) {
    CAPTURE(static_cast<int>(kind));
    CHECK(look(above, down, 1000, kind) == doctest::Approx(full).epsilon(0.02));
    CHECK(look(above, down, 4500, kind) < 0.02f);
    CHECK(look(below, up, 1000, kind) == doctest::Approx(full).epsilon(0.02));
    CHECK(look(below, up, 4500, kind) < 0.02f);
    CHECK(look(below, ahead, 300, kind) == doctest::Approx(full).epsilon(0.02));
  }

  // The higher in the clouds, the more sun, and above them all of it.
  scene.sun = {.direction = normalize({0.3f, 1, 0.2f}), .color = {1, 0, 0}, .intensity = 2, .shadows = false};
  scene.clouds.density = 0.002f;
  auto lit = [&](f32 height) {
    wall = {studio.cube, studio.white, transform({0, height - 1, 0}, {}, {4, 1, 4})};
    scene.instances = std::span(&wall, 1);
    scene.camera = {.position = {0, height + 2, 0}, .rotation = look_at({0, 2, 0}, {0, 0, -0.1f})};
    return settle();
  };
  auto ground = lit(100);
  auto lower = lit(2100);
  auto upper = lit(2900);
  auto free = lit(4000);
  scene.clouds.cover = 0;
  CHECK(free == doctest::Approx(lit(4000)).epsilon(0.02));
  CHECK(ground < lower);
  CHECK(lower < upper);
  CHECK(upper < free);
}

TEST_CASE("coats, cloth and skin send on light as they should")
{
  Studio studio;
  auto round = ball(64, 128);
  auto mesh = studio.mesh({.vertices = round.vertices, .indices = round.indices});
  Vec3 even{0.5f, 0, 0};
  Instance thing{mesh, studio.white, transform({0, 0, -4})};
  Scene scene{
    .camera = {.field_of_view = 0.6f},
    .instances = std::span(&thing, 1),
    .sun = {.intensity = 0, .shadows = false},
    .sky = {even, even, even},
  };
  auto draw = [&](const MaterialDesc &desc) {
    thing.material = studio.material(desc);
    auto picture = studio.draw(scene);
    studio.renderer().destroy(thing.material);
    return picture;
  };
  // Parts of the radius from the middle of the ball.
  auto at = [](const Picture &picture, f32 x, u32 channel = 0) {
    return linear(picture.at(0.5f + x * 0.41f, 0.5f, channel));
  };

  // Under an even sky nothing may send on more than it gets, and white must not lose much.
  MaterialDesc white{.color = {1, 1, 1, 1}, .roughness = 0.6f};
  auto coated = white;
  coated.clear_coat = 1;
  auto velvet = white;
  velvet.sheen = {1, 1, 1};
  auto skin = white;
  skin.scatter_distance = 0.1f;
  auto everything = coated;
  everything.sheen = {1, 1, 1};
  everything.scatter_distance = 0.1f;
  for (auto &desc : {white, coated, velvet, skin, everything}) {
    CAPTURE(desc.clear_coat);
    CAPTURE(desc.sheen.x);
    CAPTURE(desc.scatter_distance);
    auto picture = draw(desc);
    for (f32 x : {0.0f, 0.4f, 0.7f, 0.9f}) {
      CAPTURE(x);
      CHECK(at(picture, x) < 0.53f);
      CHECK(at(picture, x) > 0.4f);
    }
  }

  // A coat mirrors the sun even where the surface below is rough and black.
  scene.sky = {black, black, black};
  scene.sun = {.direction = {0, 0, 1}, .color = {1, 0, 0}, .intensity = 1, .shadows = false};
  MaterialDesc coal{.color = {0, 0, 0, 1}, .roughness = 1};
  CHECK(at(draw(coal), 0) < 0.05f);
  coal.clear_coat = 1;
  CHECK(at(draw(coal), 0) > 0.7f);
  CHECK(at(draw(coal), 0.5f) < 0.05f);
  // Fibres do the opposite, and shine where the surface turns away.
  coal.clear_coat = 0;
  coal.sheen = {1, 1, 1};
  coal.sheen_roughness = 0.4f;
  auto cloth = draw(coal);
  CHECK(at(cloth, 0) < 0.06f);
  CHECK(at(cloth, 0.9f) > at(cloth, 0) + 0.06f);

  // In skin, light goes past the edge of the shadow, and red the farthest.
  scene.sun = {.direction = {1, 0, 0}, .color = {1, 1, 1}, .intensity = 1.5f, .shadows = false};
  MaterialDesc plain{.color = {0.8f, 0.8f, 0, 1}, .roughness = 1};
  auto hard = draw(plain);
  plain.scatter_distance = 0.4f;
  plain.scatter_color = {1, 0.3f, 0};
  auto soft = draw(plain);
  CHECK(at(hard, -0.12f) < 0.001f);
  CHECK(at(soft, -0.12f) > 0.01f);
  CHECK(at(soft, -0.12f) > at(soft, -0.12f, 1) * 1.5f);
  // It only moves, and a colour that does not spread stays where it was.
  auto sum = [](const Picture &picture) {
    f32 out = 0;
    for (auto pixel : picture.pixels) {
      out += linear(static_cast<i32>(pixel & 255));
    }
    return out;
  };
  CHECK(sum(soft) == doctest::Approx(sum(hard)).epsilon(0.1));
  plain.scatter_color = {0, 1, 0};
  auto green = draw(plain);
  for (f32 x : {-0.12f, 0.15f, 0.5f}) {
    CAPTURE(x);
    CHECK(std::abs(at(green, x) - at(hard, x)) < 0.01f);
  }

  // It does not reach things next to it that are not skin.
  Instance neighbours[] = {
    {studio.cube, studio.white, transform({-1, 0, -5})},
    {studio.cube, studio.material({.color = {1, 0, 0, 1}, .roughness = 1}), transform({1, 0, -5})},
  };
  scene.instances = neighbours;
  scene.sun.direction = {0, 0, 1};
  auto before = studio.draw(scene);
  neighbours[1].material = studio.material({.color = {1, 0, 0, 1}, .roughness = 1, .scatter_distance = 0.4f});
  auto after = studio.draw(scene);
  for (f32 x : {0.3f, 0.45f, 0.49f}) {
    CAPTURE(x);
    CHECK(std::abs(before.at(x, 0.5f, 1) - after.at(x, 0.5f, 1)) <= 1);
  }
  // Even light stays even.
  CHECK(std::abs(before.at(0.75f, 0.5f, 0) - after.at(0.75f, 0.5f, 0)) <= 6);

  // The sun shines through what is thin.
  scene.sun = {.direction = {0, 0, -1}, .color = {1, 0, 0}, .intensity = 3, .shadow_distance = 8};
  auto through = [&](f32 thickness, f32 distance) {
    Instance plate{
      studio.cube,
      studio.material({.color = {1, 1, 1, 1}, .roughness = 1, .scatter_distance = distance}),
      transform({0, 0, -4 - thickness / 2}, {}, {1, 1, thickness / 2}),
    };
    scene.instances = std::span(&plate, 1);
    return linear(studio.draw(scene).at(0.5f, 0.5f, 0));
  };
  auto ear = through(0.02f, 0.1f);
  CHECK(ear > 0.2f);
  CHECK(through(0.1f, 0.1f) < ear);
  CHECK(through(1, 0.1f) < 0.01f);
  CHECK(through(0.02f, 0) < 0.01f);
}
