#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "studio.hpp"

using namespace dazzle;
using namespace dazzle::test;

namespace {

constexpr f32 unit = 1 / 21.85f;

/// A floor and a box over its middle, from above, with a sun in the east.
Scene from_above(std::span<const Instance> instances)
{
  return {
    .camera = {.position = {0, 20, 0}, .rotation = look_at({0, 20, 0}, {}), .field_of_view = 1},
    .instances = instances,
    .sun = {.direction = {1, 1, 0}, .color = {1, 1, 1}, .intensity = 3},
    .sky = {black, black, black},
  };
}

u32 differences(const Picture &a, const Picture &b, i32 steps = 0)
{
  u32 out = 0;
  REQUIRE(a.pixels.size() == b.pixels.size());
  for (std::size_t i = 0; i < std::min(a.pixels.size(), b.pixels.size()); ++i) {
    bool differs = false;
    for (u32 shift : {0u, 8u, 16u, 24u}) {
      auto x = static_cast<i32>(a.pixels[i] >> shift & 255);
      auto y = static_cast<i32>(b.pixels[i] >> shift & 255);
      differs = differs || std::abs(x - y) > steps;
    }
    out += differs;
  }
  return out;
}

/// The layout of Constants in program.hlsl.
struct RectConstants {
  std::array<f32, 4> place;
  std::array<f32, 4> color;
  f32 depth = 0;
  u32 lit = 0;
};

/// A program with a pass of its own.
struct Painter {
  Pipeline pipeline;
  RectConstants constants;
  bool writes_depth = false;
  u32 calls = 0;
  StageInput seen;

  static void record(void *context, Frame &frame, const StageInput &input)
  {
    auto &self = *static_cast<Painter *>(context);
    ++self.calls;
    self.seen = input;
    RenderPassDesc desc{.name = "Painter"};
    if (input.target) {
      desc.colors = {{.texture = input.target, .load = Load::load}};
    } else {
      desc.colors = {{.texture = input.light, .load = Load::load}, {.texture = input.motion, .load = Load::load}};
      desc.depth = {.texture = input.depth, .load = Load::load, .read_only = !self.writes_depth};
      if (!self.writes_depth) {
        desc.uses.assign(input.uses.begin(), input.uses.end());
      }
    }
    auto pass = frame.render(desc);
    pass.uniforms(1, input.frame_data);
    pass.constants(self.constants);
    if (pass.bind(self.pipeline)) {
      pass.draw(6);
    }
  }
};

Pipeline painter(Studio &studio, const char *pixel, bool depth_write)
{
  GraphicsPipelineDesc desc{
    .vertex = TestDevice::shader("RectVS"),
    .pixel = TestDevice::shader(pixel),
    .colors = {{Format::rgba16_float}, {Format::rg16_float}},
    .depth = Format::d32_float,
    .depth_write = depth_write,
    .cull = Cull::none,
  };
  if (std::string_view(pixel) == "FlatPS") {
    desc.colors = {{studio.device->description(studio.target).format}};
    desc.depth = Format::none;
  }
  auto made = studio.device->create_pipeline(desc);
  REQUIRE(made);
  return made.value_or(Pipeline{});
}

} // namespace

TEST_CASE("the program draws before surfaces, after them and over the picture")
{
  Studio studio;
  Instance box{studio.cube, studio.white, transform({}, {}, {3, 3, 3})};
  auto scene = from_above({&box, 1});
  auto plain = studio.draw(scene);

  SUBCASE("before surfaces")
  {
    // A wall of light over the left half, 10 in front of the camera: nearer than the box.
    for (bool nearer : {true, false}) {
      Painter wall{painter(studio, "RectPS", true)};
      wall.constants = {{-1, -1, 0, 1}, {0, 0, 0.5f, 1}, 0.05f / (nearer ? 10 : 30)};
      wall.writes_depth = true;
      ScenePass pass{Stage::before_surfaces, &Painter::record, &wall};
      scene.passes = {&pass, 1};
      auto picture = studio.draw(scene);
      CHECK(wall.calls == 1);
      CHECK(picture.at(0.1f, 0.5f, 2) > 150);
      CHECK((picture.at(0.45f, 0.5f, 0) > 50) == !nearer);
      CHECK(picture.at(0.55f, 0.5f, 0) == plain.at(0.55f, 0.5f, 0));
    }
  }
  SUBCASE("with the light of the scene")
  {
    // A floor of the program looks like one of Dazzle, shadow included.
    Instance instances[] = {
      {studio.cube, studio.white, transform({0, 4, 0})},
      {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
    };
    Light lamp{.position = {-5, 3, 5}, .range = 10, .color = {1, 0, 0}, .intensity = 40, .shadows = true};
    scene.instances = instances;
    scene.lights = {&lamp, 1};
    auto expected = studio.draw(scene);
    scene.instances = std::span(instances).first(1);
    Painter floor{painter(studio, "RectPS", false)};
    floor.constants = {{-1, -1, 1, 1}, {0.5f, 0.5f, 0.5f, 1}, 0.05f / 20, 1};
    ScenePass pass{Stage::before_surfaces, &Painter::record, &floor};
    scene.passes = {&pass, 1};
    auto found = studio.draw(scene);
    // The box is nearer than the floor, which the test of depth has to find out.
    CHECK(differences(expected, found, 3) < side * side / 200);
  }
  SUBCASE("after surfaces")
  {
    Painter glass{painter(studio, "RectPS", false)};
    glass.constants = {{-1, -1, 1, 1}, {0, 0.5f, 0, 1}, 0.05f / 19};
    ScenePass pass{Stage::after_surfaces, &Painter::record, &glass};
    scene.passes = {&pass, 1};
    auto picture = studio.draw(scene);
    CHECK(glass.seen.solid_light);
    CHECK(glass.seen.solid_depth);
    // The top of the box is 17 away, and nothing else is there.
    CHECK(picture.at(0.5f, 0.5f, 1) == plain.at(0.5f, 0.5f, 1));
    CHECK(picture.at(0.1f, 0.1f, 1) > 150);
  }
  SUBCASE("after tone mapping")
  {
    Painter panel{painter(studio, "FlatPS", false)};
    panel.constants = {{-1, 0, 0, 1}, {0.2f, 0.4f, 0.6f, 1}};
    ScenePass pass{Stage::after_tone_mapping, &Painter::record, &panel};
    scene.passes = {&pass, 1};
    auto picture = studio.draw(scene);
    // The target turns linear numbers into sRGB.
    CHECK(picture.at(0.1f, 0.1f, 0) == 124);
    CHECK(picture.at(0.1f, 0.1f, 2) == 203);
    CHECK(picture.at(0.6f, 0.6f, 0) == plain.at(0.6f, 0.6f, 0));
  }
}

TEST_CASE("antialiasing keeps small things that show briefly if their pass asks for it")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  Studio studio(options);
  Instance box{studio.cube, studio.white, transform({}, {}, {3, 3, 3})};
  auto scene = from_above({&box, 1});
  for (bool brief : {false, true}) {
    CAPTURE(brief);
    scene.passes = {};
    for (u32 i = 0; i < 16; ++i) {
      studio.draw(scene);
    }
    GraphicsPipelineDesc desc{
      .vertex = TestDevice::shader("RectVS"),
      .pixel = TestDevice::shader("RectPS"),
      .colors = {{.format = Format::rgba16_float, .blend = Blend::premultiplied, .lowers_alpha = brief},
        {.format = Format::rg16_float, .write_mask = 0}},
      .depth = Format::d32_float,
      .depth_write = false,
      .cull = Cull::none,
    };
    auto pipeline = studio.device->create_pipeline(desc);
    REQUIRE(pipeline);
    Painter spark{pipeline.value_or(Pipeline{})};
    // One pixel wide.
    spark.constants = {{-0.5f, -1, -0.5f + 2.0f / side, 1}, {0, 0, 0.5f, 1}, 0.05f / 10};
    ScenePass pass{Stage::after_surfaces, &Painter::record, &spark};
    scene.passes = {&pass, 1};
    auto brightest = [&] {
      auto picture = studio.draw(scene);
      u32 out = 0;
      for (i32 x = -2; x <= 2; ++x) {
        out = std::max<u32>(out, picture.at(0.25f + static_cast<f32>(x) / side, 0.5f, 2));
      }
      return out;
    };
    CHECK((brightest() > 130) == brief);
    // Nothing of it stays.
    scene.passes = {};
    brightest();
    CHECK(brightest() < 30);
  }
}

TEST_CASE("blended surfaces see what is behind them")
{
  Studio studio;
  auto code = SurfaceCode::load("Water");
  REQUIRE(code);
  if (!code) {
    return;
  }
  auto shader = studio.renderer().create_surface_shader({.code = *code});
  REQUIRE(shader);
  auto water = studio.material({.surface = Surface::blended, .shader = *shader});
  Instance instances[] = {
    {studio.cube, studio.white, transform({5, -5, 0}, {}, {2, 1, 2})},
    {studio.cube, water, transform({0, -0.01f, 0}, {}, {20, 0.01f, 20})},
  };
  auto scene = from_above(instances);
  scene.refraction = true;
  auto picture = studio.draw(scene);
  // The box lies at 5 below, which is 25 from the camera, and shows a quarter of the picture farther left.
  auto x = 0.5f + 5 * unit * 20 / 24;
  CHECK(picture.at(x - 0.25f, 0.5f, 1) > 100);
  CHECK(picture.at(x - 0.25f, 0.5f, 0) < 30);
  CHECK(picture.at(x, 0.5f, 1) < 30);
  // Four metres of water.
  CHECK(std::abs(picture.at(x, 0.5f, 2) - 170) < 15);
}

TEST_CASE("each view remembers its own last picture")
{
  RendererOptions options{.shadow_size = 1024, .ambient_occlusion = false, .bloom = 0};
  Instance box{};
  // What both cameras see alone, and then together.
  auto run = [&](bool first, bool second, std::array<Picture, 2> &out) {
    Studio studio(options);
    box = {studio.cube, studio.white, transform({}, rotation({0, 1, 0}, 0.4f), {3, 3, 3})};
    auto small = studio.device.target(64, 96, {.format = options.target});
    auto view = studio.renderer().create_view();
    REQUIRE(view);
    if (!view) {
      return;
    }
    for (u32 i = 0; i < 12; ++i) {
      Readback pictures[2];
      studio.device.frame([&](Frame &frame) {
        auto scene = from_above({&box, 1});
        scene.camera.position.x = static_cast<f32>(i) * 0.1f;
        if (first) {
          CHECK(studio.renderer().draw(frame, scene, studio.target));
          pictures[0] = frame.read_back(studio.target);
        }
        if (second) {
          scene.camera.position = {0, 5, static_cast<f32>(i) * 0.1f};
          CHECK(studio.renderer().draw(frame, scene, small, *view));
          pictures[1] = frame.read_back(small);
        }
      });
      if (first) {
        out[0].pixels = studio.device.read<u32>(pictures[0]);
      }
      if (second) {
        out[1].pixels = studio.device.read<u32>(pictures[1]);
      }
    }
    studio.renderer().destroy(*view);
  };
  std::array<Picture, 2> alone;
  std::array<Picture, 2> together;
  run(true, false, alone);
  run(false, true, alone);
  run(true, true, together);
  CHECK(differences(alone[0], together[0], 1) == 0);
  CHECK(differences(alone[1], together[1], 1) == 0);
}

TEST_CASE("a view with a transparent background")
{
  for (bool antialiasing : {false, true}) {
    auto options = Studio::plain;
    options.antialiasing = antialiasing;
    Studio studio(options);
    auto view = studio.renderer().create_view({.transparent = true});
    REQUIRE(view);
    if (!view) {
      return;
    }
    auto glass = studio.material({.color = {1, 1, 1, 0.5f}, .surface = Surface::blended});
    Instance instances[] = {
      {studio.cube, studio.white, transform({}, rotation({0, 1, 0}, 0.3f), {3, 3, 3})},
      {studio.cube, glass, transform({8, 0, 0}, {}, {2, 2, 2})},
    };
    auto scene = from_above(instances);
    scene.sky = {};
    Picture picture;
    for (u32 i = 0; i < 16; ++i) {
      Readback readback;
      studio.device.frame([&](Frame &frame) {
        CHECK(studio.renderer().draw(frame, scene, studio.target, *view));
        readback = frame.read_back(studio.target);
      });
      picture.pixels = studio.device.read<u32>(readback);
    }
    CHECK(picture.at(0.5f, 0.5f, 3) == 255);
    CHECK(picture.at(0.1f, 0.1f, 3) == 0);
    auto through = picture.at(0.5f + 8 * unit * 20 / 18, 0.5f, 3);
    CHECK(through > 110);
    CHECK(through < 200);
    u32 edges = 0;
    u32 dark = 0;
    for (auto pixel : picture.pixels) {
      auto alpha = pixel >> 24;
      bool inside_edge = alpha > 30 && alpha < 110;
      edges += inside_edge;
      dark += inside_edge && (pixel & 255) < 60;
    }
    // Only antialiasing knows half covered pixels, and those are as bright as the box itself.
    CHECK((edges > 50) == antialiasing);
    CHECK(dark < edges / 4 + 1);
  }
}

TEST_CASE("the sky of the program fills the background, and lights and colours things")
{
  Studio studio;
  auto code = SkyCode::load("Evening");
  auto second = SkyCode::load("Second");
  REQUIRE(code);
  REQUIRE(second);
  if (!code || !second) {
    return;
  }
  auto &renderer = studio.renderer();
  auto made = renderer.create_sky_shader({.code = *code});
  REQUIRE(made);
  if (!made) {
    return;
  }
  auto mirror = studio.material({.color = {1, 1, 1, 1}, .roughness = 0, .metalness = 1});
  auto shape = ball();
  auto round = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
  Instance instances[] = {
    {round, studio.white, transform({-5, 0, 0}, {}, {3, 3, 3})},
    {round, mirror, transform({5, 0, 0}, {}, {3, 3, 3})},
  };
  auto draw = [&](f32 strength) {
    auto scene = from_above(instances);
    // Seen from the south this time.
    scene.camera.position = {0, 0, 20};
    scene.camera.rotation = {};
    scene.sun.intensity = 0;
    scene.sky.shader = *made;
    scene.constants = std::as_bytes(std::span(&strength, 1));
    return studio.draw(scene);
  };
  auto picture = draw(1);
  CHECK(picture.at(0.5f, 0.05f, 1) > 150);
  auto left = 0.5f - 5 * unit;
  auto right = 0.5f + 5 * unit;
  // The east lights that side of the ball, without any green.
  CHECK(picture.at(left + 2.5f * unit, 0.5f, 0) > picture.at(left - 2.5f * unit, 0.5f, 0) + 60);
  CHECK(picture.at(left, 0.5f, 1) < 10);
  CHECK(picture.at(right + 2 * unit, 0.5f, 0) > 150);
  CHECK(picture.at(right - 2 * unit, 0.5f, 0) < 60);
  // Everything follows at once.
  auto darker = draw(0.1f);
  CHECK(darker.at(left + 2.5f * unit, 0.5f, 0) < picture.at(left + 2.5f * unit, 0.5f, 0) - 60);
  CHECK(darker.at(right + 2 * unit, 0.5f, 0) < picture.at(right + 2 * unit, 0.5f, 0) - 60);
  CHECK_FALSE(renderer.reload(*made, {.code = {}}));
  CHECK(differences(draw(0.1f), darker) == 0);
  CHECK(renderer.reload(*made, {.code = *second}));
  auto blue = draw(0.5f);
  CHECK(blue.at(0.5f, 0.05f, 2) > 150);
  CHECK(blue.at(left, 0.5f, 2) > 100);
  CHECK(blue.at(left, 0.5f, 0) < 10);
  renderer.destroy(*made);
}

TEST_CASE("the light that a made sky sends equals that of a picture of it")
{
  Studio studio;
  auto code = SkyCode::load("Evening");
  REQUIRE(code);
  if (!code) {
    return;
  }
  auto made = studio.renderer().create_sky_shader({.code = *code});
  std::vector<Vec3> pixels;
  for (u32 y = 0; y < 128; ++y) {
    for (u32 x = 0; x < 256; ++x) {
      auto around = ((static_cast<f32>(x) + 0.5f) / 256 - 0.5f) * 6.2831853f;
      auto down = (static_cast<f32>(y) + 0.5f) / 128 * 3.1415927f;
      pixels.push_back({std::max(std::sin(around) * std::sin(down), 0.0f), 0, 0});
    }
  }
  auto photo = studio.renderer().create_environment({.pixels = pixels, .width = 256, .height = 128, .size = 64});
  REQUIRE(made);
  REQUIRE(photo);
  if (!made || !photo) {
    return;
  }
  auto shape = ball();
  auto round = studio.mesh({.vertices = shape.vertices, .indices = shape.indices});
  Instance instance{round, studio.white, transform({}, {}, {9, 9, 9})};
  auto scene = from_above({&instance, 1});
  scene.sun.intensity = 0;
  f32 strength = 1;
  scene.constants = std::as_bytes(std::span(&strength, 1));
  scene.sky.shader = *made;
  auto from_shader = studio.draw(scene);
  scene.sky.shader = {};
  scene.sky.environment = *photo;
  auto from_photo = studio.draw(scene);
  for (f32 x : {0.25f, 0.4f, 0.5f, 0.6f, 0.75f}) {
    CHECK(std::abs(from_shader.at(x, 0.5f, 0) - from_photo.at(x, 0.5f, 0)) < 4);
  }
}

TEST_CASE("haze takes on the colour of the sky")
{
  Studio studio;
  Instance wall{studio.cube, studio.white, transform({0, 0, -300}, {}, {100, 100, 1})};
  Scene scene{
    .instances = {&wall, 1},
    .sun = {.direction = {0, 1, 0}, .intensity = 0},
    .sky = {{0, 0, 0.5f}, {0, 0, 0.5f}, {0, 0, 0.5f}},
    .fog = {.density = 0.05f, .falloff = 0, .color = {0.5f, 0, 0}, .sun = 0},
  };
  auto own = studio.draw(scene);
  CHECK(own.at(0.5f, 0.5f, 0) > 150);
  CHECK(own.at(0.5f, 0.5f, 2) < 20);
  scene.fog.sky = 1;
  auto sky = studio.draw(scene);
  CHECK(sky.at(0.5f, 0.5f, 0) < 20);
  CHECK(sky.at(0.5f, 0.5f, 2) > 150);
}

TEST_CASE("leaves let light through, in their own colour")
{
  Studio studio;
  Shape sheet;
  for (auto corner : {Vec2{-1, -1}, Vec2{1, -1}, Vec2{1, 1}, Vec2{-1, 1}}) {
    sheet.vertices.push_back({.position = {corner.x, 0, -corner.y}});
  }
  sheet.indices = {0, 1, 2, 0, 2, 3};
  auto mesh = studio.mesh({.vertices = sheet.vertices, .indices = sheet.indices});
  auto draw = [&](Vec3 translucency) {
    auto leaf = studio.material(
      {.color = {0.2f, 0.6f, 0.1f, 1}, .roughness = 1, .translucency = translucency, .two_sided = true});
    Instance instance{mesh, leaf, transform({}, {}, {5, 1, 5})};
    auto scene = from_above({&instance, 1});
    scene.camera = {.position = {0, -20, 0}, .rotation = look_at({0, -20, 0}, {}), .field_of_view = 1};
    return studio.draw(scene);
  };
  CHECK(draw({}).at(0.5f, 0.5f, 1) < 10);
  auto lit = draw({1, 1, 1});
  CHECK(lit.at(0.5f, 0.5f, 1) > 100);
  CHECK(lit.at(0.5f, 0.5f, 1) > lit.at(0.5f, 0.5f, 0) + 40);
}

TEST_CASE("hair has a white highlight and a coloured one beside it")
{
  Studio studio;
  // A cylinder of hair that stands upright in front of the camera, with strands along it and roots at the top.
  Shape head;
  for (u32 i = 0; i <= 64; ++i) {
    for (u32 j = 0; j <= 64; ++j) {
      auto angle = (static_cast<f32>(i) / 64 - 0.5f) * 3.1415927f;
      // It bulges, so that one place mirrors the light and another does not.
      auto bend = (static_cast<f32>(j) / 64 - 0.5f) * 2.4f;
      Vec3 normal{std::sin(angle) * std::cos(bend), -std::sin(bend), std::cos(angle) * std::cos(bend)};
      head.vertices.push_back({
        .position = normal,
        .normal = normal,
        .tangent = {std::cos(angle), 0, -std::sin(angle), 1},
        .uv = {static_cast<f32>(i) / 64, static_cast<f32>(j) / 64},
      });
    }
  }
  for (u32 i = 0; i < 64; ++i) {
    for (u32 j = 0; j < 64; ++j) {
      auto corner = i * 65 + j;
      for (auto index : {corner, corner + 1, corner + 65, corner + 65, corner + 1, corner + 66}) {
        head.indices.push_back(index);
      }
    }
  }
  auto mesh = studio.mesh({.vertices = head.vertices, .indices = head.indices});
  auto brown = studio.material({.color = {0.35f, 0.12f, 0.04f, 1}, .roughness = 0.3f, .hair = true, .two_sided = true});
  Instance instance{mesh, brown};
  Scene scene{
    .camera = {.position = {0, 0, 3}, .field_of_view = 0.8f},
    .instances = {&instance, 1},
    .sun = {.direction = {0, 0.3f, 1}, .color = {1, 1, 1}, .intensity = 3, .shadows = false},
    .sky = {black, black, black},
  };
  auto picture = studio.draw(scene);
  // Going down the middle, light is whitest at one height, and brightest in red at another.
  f32 whitest = 0;
  f32 reddest = 0;
  i32 most_blue = 0;
  f32 most_red = 0;
  for (f32 y = 0.15f; y < 0.85f; y += 1.0f / side) {
    auto red = picture.at(0.5f, y, 0);
    auto blue = picture.at(0.5f, y, 2);
    if (blue > most_blue) {
      most_blue = blue;
      whitest = y;
    }
    auto colored = static_cast<f32>(red) / static_cast<f32>(std::max(blue, 1)) * (red > 60 ? 1.0f : 0.0f);
    if (colored > most_red) {
      most_red = colored;
      reddest = y;
    }
  }
  CHECK(most_blue > 60);
  CHECK(std::abs(whitest - reddest) > 0.03f);
}

TEST_CASE("soft surfaces show a part of their pixels, and antialiasing blends them")
{
  for (bool antialiasing : {false, true}) {
    auto options = Studio::plain;
    options.antialiasing = antialiasing;
    Studio studio(options);
    auto fur = studio.material(
      {.color = {1, 1, 1, 0.25f}, .roughness = 1, .emission = {0.2f, 0.2f, 0.2f}, .surface = Surface::soft});
    Instance instance{studio.cube, fur, transform({}, {}, {20, 1, 20})};
    auto scene = from_above({&instance, 1});
    scene.sun.intensity = 0;
    Picture picture;
    for (u32 i = 0; i < 32; ++i) {
      picture = studio.draw(scene);
    }
    u32 lit = 0;
    f64 sum = 0;
    f64 square = 0;
    for (auto pixel : picture.pixels) {
      auto value = static_cast<f64>(pixel & 255);
      lit += value > 30;
      sum += value / (side * side);
      square += value * value / (side * side);
    }
    auto spread = std::sqrt(std::max(square - sum * sum, 0.0));
    if (antialiasing) {
      CHECK(spread < 12);
    } else {
      CHECK(std::abs(static_cast<f64>(lit) / (side * side) - 0.25) < 0.03);
    }
  }
}

TEST_CASE("options change while everything stays")
{
  Studio studio({.shadow_size = 512, .light_shadows = 0, .ambient_occlusion = false, .bloom = 0});
  auto &renderer = studio.renderer();
  Instance instances[] = {
    {studio.cube, studio.white, transform({0, -1, 0}, {}, {20, 1, 20})},
    {studio.cube, studio.white, transform({0, 4, 0})},
  };
  Light lamp{.position = {5, 6, 5}, .range = 20, .intensity = 50, .shadows = true};
  auto scene = from_above(instances);
  scene.lights = {&lamp, 1};
  auto draw = [&] {
    Picture out;
    // A multiple of the 8 places that antialiasing looks at, so that every run starts at the same one.
    for (u32 i = 0; i < 24; ++i) {
      out = studio.draw(scene);
    }
    return out;
  };
  auto first = draw();
  auto original = renderer.options();
  auto better = original;
  better.shadow_size = 2048;
  better.light_shadows = 6;
  better.ambient_occlusion = true;
  better.bloom = 0.04f;
  better.ray_traced_light = true;
  better.ray_traced_reflections = true;
  CHECK(renderer.change(better));
  CHECK(renderer.options().shadow_size == 2048);
  auto second = draw();
  CHECK(differences(first, second, 4) > 500);
  // As if the renderer had been made that way.
  {
    Studio fresh(better);
    Instance same[] = {
      {fresh.cube, fresh.white, instances[0].transform},
      {fresh.cube, fresh.white, instances[1].transform},
    };
    auto again = scene;
    again.instances = same;
    Picture expected;
    for (u32 i = 0; i < 24; ++i) {
      expected = fresh.draw(again);
    }
    CHECK(differences(second, expected, 12) < side * side / 50);
  }
  better.antialiasing = false;
  CHECK(renderer.change(better));
  draw();
  CHECK(renderer.change(original));
  CHECK(differences(draw(), first, 1) == 0);
  auto wrong = original;
  wrong.vertex_limit = 1;
  CHECK_FALSE(renderer.change(wrong));
  wrong = original;
  wrong.shadow_size = 0;
  CHECK_FALSE(renderer.change(wrong));
  CHECK(renderer.options().shadow_size == 512);
}

TEST_CASE("a pass of the program draws a mesh of the renderer")
{
  Studio studio;
  // Another mesh comes first, so this one starts somewhere in the middle of the buffers.
  constexpr Vertex corners[] = {
    {.position = {-1, -1, 0}},
    {.position = {0, -1, 0}},
    {.position = {0, 1, 0}},
    {.position = {-1, 1, 0}},
  };
  constexpr u32 indices[] = {0, 1, 2, 0, 2, 3};
  constexpr std::array<f32, 3> blue{0.2f, 0.4f, 0.6f};
  constexpr std::array colors{blue, blue, blue, blue};
  auto mesh = studio.mesh({.vertices = corners, .indices = indices, .extra = std::as_bytes(std::span(colors))});
  auto place = studio.renderer().place(mesh);
  CHECK(place.first_vertex > 0);
  CHECK(place.index_count == 6);
  CHECK(place.extra_stride == sizeof(colors[0]));
  auto format = studio.device->description(studio.target).format;
  auto pipeline = studio.device.graphics("MeshVS", "MeshPS", {.colors = {{format}}});
  Readback readback;
  studio.device.frame([&](Frame &frame) {
    auto pass = frame.render({
      .name = "Mesh",
      .colors = {{.texture = studio.target}},
      .uses = {{place.vertices, Access::sampled}, {place.extra, Access::sampled}, {place.indices, Access::indices}},
    });
    if (pass.bind(pipeline)) {
      pass.constants(std::array<u32, 5>{
        studio.device->sampled(place.vertices),
        studio.device->sampled(place.extra),
        place.first_vertex,
        place.first_extra,
        place.extra_stride,
      });
      pass.indices(place.indices);
      pass.draw_indexed(place.index_count, 1, place.first_index);
    }
    pass.end();
    readback = frame.read_back(studio.target);
  });
  Picture picture{studio.device.read<u32>(readback)};
  // The left half shows it, and its target turns linear numbers into sRGB.
  CHECK(picture.at(0.25f, 0.5f, 0) == 124);
  CHECK(picture.at(0.25f, 0.5f, 2) == 203);
  CHECK(picture.at(0.75f, 0.5f, 2) == 0);
}
