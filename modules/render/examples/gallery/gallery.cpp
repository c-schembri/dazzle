// Balls from rough to smooth and from plastic to metal, with moving lights. Options:
//   --frames N          Stop after N frames.
//   --screenshot FILE   Save the last frame as a PNG.
//   --scale S           Draw this part of the width and height and let antialiasing fill in the rest.
//   --sunset            Light it with a picture of a sunset and make the ground shine.
//   --clouds            Look up at clouds, with a fountain in front.
//   --rays              Follow light from surface to surface, and to mirrors.
//   --validation        Check every Direct3D call.
#include <dazzle/gpu/image.hpp>
#include <dazzle/gpu/swapchain.hpp>
#include <dazzle/render.hpp>
#include <dazzle/window.hpp>
#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace dazzle;

namespace {

constexpr f32 pi = 3.14159265f;

struct Options {
  u64 frames = 0;
  std::string screenshot;
  f32 scale = 1;
  bool sunset = false;
  bool clouds = false;
  bool rays = false;
  bool validation = false;
};

struct Shape {
  std::vector<Vertex> vertices;
  std::vector<u32> indices;
  std::vector<MeshLevel> levels;
};

/// A ball with a radius of 1 in several levels of detail.
Shape ball()
{
  Shape out;
  for (u32 rings : {64u, 24u, 10u}) {
    auto columns = rings * 2;
    auto first = static_cast<u32>(out.vertices.size());
    MeshLevel level{.first_index = static_cast<u32>(out.indices.size())};
    for (u32 y = 0; y <= rings; ++y) {
      for (u32 x = 0; x <= columns; ++x) {
        auto u = static_cast<f32>(x) / static_cast<f32>(columns);
        auto v = static_cast<f32>(y) / static_cast<f32>(rings);
        auto ring = std::sin(v * pi);
        Vec3 normal{std::cos(u * 2 * pi) * ring, std::cos(v * pi), -std::sin(u * 2 * pi) * ring};
        out.vertices.push_back({
          .position = normal,
          .normal = normal,
          .tangent = {-std::sin(u * 2 * pi), 0, -std::cos(u * 2 * pi), 1},
          .uv = {u, v},
        });
      }
    }
    for (u32 y = 0; y < rings; ++y) {
      for (u32 x = 0; x < columns; ++x) {
        auto corner = first + y * (columns + 1) + x;
        auto below = corner + columns + 1;
        for (auto index : {corner, below, corner + 1, corner + 1, below, below + 1}) {
          out.indices.push_back(index);
        }
      }
    }
    level.index_count = static_cast<u32>(out.indices.size()) - level.first_index;
    // How deep the flat sides lie below the round surface.
    level.error = 1 - std::cos(pi / static_cast<f32>(columns));
    out.levels.push_back(level);
  }
  out.levels.front().error = 0;
  return out;
}

Shape ground()
{
  Shape out;
  for (auto corner : {Vec2{-1, 1}, Vec2{1, 1}, Vec2{1, -1}, Vec2{-1, -1}}) {
    out.vertices.push_back({.position = {corner.x * 60, 0, corner.y * 60}, .uv = corner});
  }
  out.indices = {0, 1, 2, 0, 2, 3};
  return out;
}

/// Painted rings on the ground.
std::vector<Decal> rings()
{
  std::vector<Decal> out;
  auto down = rotation({1, 0, 0}, -pi / 2);
  for (u32 i = 0; i < 12; ++i) {
    auto angle = static_cast<f32>(i) * 2 * pi / 12;
    auto turned = rotation({0, 1, 0}, angle) * down;
    out.push_back({
      .transform = transform({5 + std::cos(angle) * 1.5f, 0, 4 - std::sin(angle) * 1.5f}, turned, {0.15f, 0.3f, 0.2f}),
      .color = {0.9f, 0.7f, 0.05f, 1},
      .roughness = 0.5f,
    });
  }
  return out;
}

/// A small fire with smoke above it.
std::vector<Particle> fire(f32 time)
{
  std::vector<Particle> out;
  constexpr u32 count = 60;
  for (u32 i = 0; i < count; ++i) {
    auto seed = static_cast<f32>(i) * 2.4f;
    auto age = std::fmod(time * 0.5f + static_cast<f32>(i) / count, 1.0f);
    bool smoke = i % 2;
    auto spread = 0.15f + age * 0.35f;
    Vec3 place{5 + std::cos(seed) * spread, age * (smoke ? 3.0f : 1.2f) + 0.2f, 4 + std::sin(seed) * spread};
    if (smoke) {
      out.push_back({.position = place, .size = 0.3f + age * 0.5f, .color = {0.12f, 0.12f, 0.13f, 0.25f * (1 - age)}});
    } else {
      out.push_back({
        .position = place,
        .size = 0.35f * (1 - age) + 0.05f,
        .color = {3, 0.9f, 0.15f, 0.5f * (1 - age)},
        .glow = 1,
      });
    }
  }
  return out;
}

/// A picture of an evening sky with a low sun and a few bands of cloud.
Result<Environment> sunset(Renderer &renderer)
{
  constexpr u32 height = 256;
  constexpr u32 width = height * 2;
  std::vector<Vec3> pixels;
  for (u32 y = 0; y < height; ++y) {
    for (u32 x = 0; x < width; ++x) {
      auto around = ((static_cast<f32>(x) + 0.5f) / width - 0.5f) * 2 * pi;
      auto up = pi / 2 - (static_cast<f32>(y) + 0.5f) / height * pi;
      if (up < 0) {
        pixels.push_back({0.05f, 0.045f, 0.05f});
        continue;
      }
      auto high = std::sqrt(up / (pi / 2));
      auto near_sun = std::exp(-((around - 0.6f) * (around - 0.6f) + (up - 0.2f) * (up - 0.2f) * 4) * 3);
      auto cloud = std::max(0.0f, std::sin(up * 40 + std::sin(around * 3) * 1.5f)) * (1 - high) * 0.4f;
      auto low = Vec3{1.0f, 0.45f, 0.2f} * (1 - high) + Vec3{0.08f, 0.13f, 0.35f} * high;
      pixels.push_back(low * (1 - cloud) + Vec3{6, 2.6f, 0.9f} * near_sun);
    }
  }
  return renderer.create_environment({.pixels = pixels, .width = width, .height = height});
}

int fail_with(std::string_view what, std::error_code error)
{
  std::fprintf(stderr, "%.*s: %s\n", static_cast<int>(what.size()), what.data(), error.message().c_str());
  return 1;
}

int run(const Options &options)
{
  auto window = Window::create({.title = "Dazzle gallery", .width = 1280, .height = 720});
  if (!window) {
    return fail_with("Window", window.error());
  }
  auto device = Device::create({.validation = options.validation});
  if (!device) {
    return fail_with("Device", device.error());
  }
  auto swapchain = Swapchain::create(*device, window->native_handle());
  if (!swapchain) {
    return fail_with("Swapchain", swapchain.error());
  }
  auto renderer = Renderer::create(
    *device,
    {.target = swapchain->format(), .ray_traced_light = options.rays, .ray_traced_reflections = options.rays});
  if (!renderer) {
    return fail_with("Renderer", renderer.error());
  }

  auto ball_shape = ball();
  auto ground_shape = ground();
  auto ball_mesh = renderer->create_mesh(
    {.vertices = ball_shape.vertices, .indices = ball_shape.indices, .levels = ball_shape.levels});
  auto ground_mesh = renderer->create_mesh({.vertices = ground_shape.vertices, .indices = ground_shape.indices});
  auto ground_material = renderer->create_material({
    .color = {0.35f, 0.36f, 0.38f, 1},
    .roughness = options.sunset ? 0.08f : 0.9f,
  });
  auto glass = renderer->create_material(
    {.color = {0.2f, 0.5f, 0.9f, 0.35f}, .roughness = 0.05f, .surface = Surface::blended});
  if (!ball_mesh || !ground_mesh || !ground_material || !glass) {
    return fail_with("Scene", make_error_code(Errc::out_of_memory));
  }

  std::vector<Instance> instances{{*ground_mesh, *ground_material}};
  constexpr u32 columns = 7;
  constexpr u32 rows = 3;
  for (u32 row = 0; row < rows; ++row) {
    for (u32 column = 0; column < columns; ++column) {
      auto roughness = static_cast<f32>(column) / (columns - 1);
      auto metalness = static_cast<f32>(row) / (rows - 1);
      auto material = renderer->create_material(
        {.color = {0.95f, 0.45f, 0.2f, 1}, .roughness = roughness, .metalness = metalness});
      if (!material) {
        return fail_with("Material", material.error());
      }
      Vec3 place{(static_cast<f32>(column) - 3) * 2.5f, 1, static_cast<f32>(row) * -2.8f};
      instances.push_back({*ball_mesh, *material, transform(place)});
    }
  }
  instances.push_back({*ball_mesh, *glass, transform({-3.7f, 1.2f, 3}, {}, {1.2f, 1.2f, 1.2f})});

  Sky sky;
  Sun sun;
  Fog fog{.density = 0.01f};
  if (options.sunset) {
    auto evening = sunset(*renderer);
    if (!evening) {
      return fail_with("Environment", evening.error());
    }
    sky.environment = *evening;
    sun = {.direction = {0.55f, 0.22f, -0.8f}, .color = {1, 0.5f, 0.25f}};
    fog = {.density = 0.002f, .color = {0.9f, 0.45f, 0.3f}};
  }

  Camera camera{.position = {0, 6, 12}, .rotation = look_at({0, 6, 12}, {0, 0.5f, -2}), .field_of_view = 0.8f};
  Clouds clouds;
  Emitter fountain;
  if (options.clouds) {
    camera.rotation = look_at({0, 6, 12}, {0, 9, -2});
    clouds.cover = 0.5f;
    fountain = {
      .position = {0, 0, -14},
      .spread = 0.15f,
      .speed = 14,
      .variety = 0.15f,
      .acceleration = {0, -9.81f, 0},
      .rate = 20000,
      .life = 3.2f,
      .start_size = 0.05f,
      .end_size = 0.1f,
      .start_color = {0.7f, 0.8f, 1, 0.6f},
      .end_color = {0.7f, 0.8f, 1, 0.2f},
    };
  }
  auto decals = rings();
  Readback last;
  bool closed = false;
  for (u64 count = 0; !closed && (!options.frames || count < options.frames); ++count) {
    for (auto &event : window->take_events()) {
      closed = closed || event.type == EventType::close;
    }
    swapchain->wait();
    // One step for each frame, so that a screenshot always shows the same.
    auto time = static_cast<f32>(count) / 60;
    std::vector<Light> lights;
    constexpr u32 light_count = 12;
    for (u32 i = 0; i < light_count; ++i) {
      auto angle = time * 0.4f + static_cast<f32>(i) * 2 * pi / light_count;
      auto hue = static_cast<f32>(i) * 2 * pi / light_count;
      lights.push_back({
        .position = {std::cos(angle) * 11, 0.6f, std::sin(angle) * 7 - 2},
        .range = 6,
        .color = {0.5f + 0.5f * std::cos(hue), 0.5f + 0.5f * std::cos(hue + 2), 0.5f + 0.5f * std::cos(hue + 4)},
        .intensity = 8,
      });
    }
    auto frame = device->begin_frame();
    if (!frame) {
      return fail_with("Frame", frame.error());
    }
    auto picture = frame->acquire(*swapchain);
    if (!picture) {
      return fail_with("Picture", picture.error());
    }
    if (*picture) {
      auto particles = fire(time);
      clouds.offset = {time * 20, 0, 0};
      fountain.time = time + 4;
      Scene scene{
        .camera = camera,
        .instances = instances,
        .lights = lights,
        .decals = decals,
        .particles = particles,
        .emitters = options.clouds ? std::span(&fountain, 1) : std::span<const Emitter>{},
        .sun = sun,
        .sky = sky,
        .clouds = clouds,
        .fog = fog,
        .render_scale = options.scale,
      };
      if (auto drawn = renderer->draw(*frame, scene, *picture); !drawn) {
        return fail_with("Draw", drawn.error());
      }
      if (!options.screenshot.empty() && count + 1 == options.frames) {
        last = frame->read_back(*picture);
      }
    }
    if (auto submitted = device->submit(std::move(*frame)); !submitted) {
      return fail_with("Submit", submitted.error());
    }
  }

  if (auto waited = device->wait_idle(); !waited) {
    return fail_with("Wait", waited.error());
  }
  auto stats = renderer->stats();
  std::printf("%u of %u instances visible, %u shadow draws\n", stats.visible, stats.instances, stats.shadow_draws);
  for (auto &pass : device->timings()) {
    std::printf("%-16s %.3f ms\n", pass.name.c_str(), pass.gpu_ms);
  }
  if (auto pixels = device->read(last)) {
    if (auto saved = save_png(options.screenshot, *pixels, swapchain->width(), swapchain->height()); !saved) {
      return fail_with("Screenshot", saved.error());
    }
  }
  return device->validation_errors() ? 1 : 0;
}

} // namespace

int main(int count, char **arguments)
{
  Options options;
  for (int i = 1; i < count; ++i) {
    std::string_view argument = arguments[i];
    if (argument == "--frames" && i + 1 < count) {
      options.frames = std::strtoull(arguments[++i], nullptr, 10);
    } else if (argument == "--screenshot" && i + 1 < count) {
      options.screenshot = arguments[++i];
    } else if (argument == "--scale" && i + 1 < count) {
      options.scale = std::strtof(arguments[++i], nullptr);
    } else if (argument == "--sunset") {
      options.sunset = true;
    } else if (argument == "--clouds") {
      options.clouds = true;
    } else if (argument == "--rays") {
      options.rays = true;
    } else if (argument == "--validation") {
      options.validation = true;
    } else {
      std::fprintf(stderr, "Unknown option: %s\n", arguments[i]);
      return 1;
    }
  }
  return run(options);
}
