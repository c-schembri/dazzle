// Spinning fans, drawn with half of the width and height, scaled up by FSR and shown with pictures in between. Options:
//   --frames N       Stop after N drawn frames.
//   --plain          Without upscaler and pictures in between.
//   --limit FPS      Let the driver draw no more than this, through Anti-Lag 2 or Reflex.
//   --validation     Check every Direct3D call.
#include <dazzle/fsr.hpp>
#include <dazzle/latency.hpp>
#include <dazzle/window.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

using namespace dazzle;

namespace {

struct Options {
  u64 frames = 0;
  u32 limit = 0;
  bool plain = false;
  bool validation = false;
};

struct Shape {
  std::vector<Vertex> vertices;
  std::vector<u32> indices;
};

/// A box that reaches from -1 to 1.
Shape box()
{
  Shape out;
  constexpr Vec3 normals[]{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  for (auto normal : normals) {
    Vec3 side{normal.y, normal.z, normal.x};
    auto up = cross(normal, side);
    auto first = static_cast<u32>(out.vertices.size());
    for (Vec2 corner : {Vec2{-1, -1}, Vec2{1, -1}, Vec2{1, 1}, Vec2{-1, 1}}) {
      out.vertices.push_back({
        .position = normal + side * corner.x + up * corner.y,
        .normal = normal,
        .tangent = {side.x, side.y, side.z, 1},
        .uv = {corner.x, corner.y},
      });
    }
    for (u32 index : {0u, 1u, 2u, 0u, 2u, 3u}) {
      out.indices.push_back(first + index);
    }
  }
  return out;
}

Quat around_z(f32 angle)
{
  return {0, 0, std::sin(angle / 2), std::cos(angle / 2)};
}

int fail_with(std::string_view what, std::error_code error)
{
  std::fprintf(stderr, "%.*s: %s\n", static_cast<int>(what.size()), what.data(), error.message().c_str());
  return 1;
}

int run(const Options &options)
{
  auto window = Window::create({.title = "Dazzle fans", .width = 1280, .height = 720});
  if (!window) {
    return fail_with("Window", window.error());
  }
  auto device = Device::create({.validation = options.validation});
  if (!device) {
    return fail_with("Device", device.error());
  }

  // These go before the device, and after everything that uses them.
  std::optional<FsrUpscaler> upscaler;
  std::optional<FsrFrameGenerator> generator;
  LatencyReducer latency(*device, {.maximum_fps = options.limit});
  SwapchainOptions display{.vsync = false};
  RendererOptions drawing;
  if (!options.plain) {
    // Cards without FSR still draw, just with the antialiasing of Dazzle.
    if (auto made = FsrUpscaler::create(*device, {.sharpness = 0.3f})) {
      upscaler = std::move(*made);
      drawing.upscaler = upscaler->hook();
    }
    if (auto made = FsrFrameGenerator::create(*device)) {
      generator = std::move(*made);
      drawing.frame_generator = generator->hook();
      display.hooks.push_back(generator->present_hook());
    }
  }
  display.hooks.push_back(latency.hook());

  auto swapchain = Swapchain::create(*device, window->native_handle(), display);
  if (!swapchain) {
    return fail_with("Swapchain", swapchain.error());
  }
  drawing.target = swapchain->format();
  auto renderer = Renderer::create(*device, drawing);
  if (!renderer) {
    return fail_with("Renderer", renderer.error());
  }
  auto shape = box();
  auto mesh = renderer->create_mesh({.vertices = shape.vertices, .indices = shape.indices});
  auto blade = renderer->create_material({.color = {0.9f, 0.5f, 0.2f, 1}, .roughness = 0.4f});
  auto floor = renderer->create_material({.color = {0.3f, 0.32f, 0.35f, 1}, .roughness = 0.9f});
  if (!mesh || !blade || !floor) {
    return fail_with("Scene", make_error_code(Errc::out_of_memory));
  }

  auto start = std::chrono::steady_clock::now();
  auto seconds = [&] {
    return std::chrono::duration<f32>(std::chrono::steady_clock::now() - start).count();
  };
  f32 last_time = 0;
  u64 between = 0;
  u64 count = 0;
  bool closed = false;
  for (; !closed && (!options.frames || count < options.frames); ++count) {
    swapchain->wait();
    latency.wait();
    for (auto &event : window->take_events()) {
      closed = closed || event.type == EventType::close;
    }
    auto time = seconds();
    auto step = time - last_time;
    std::vector<Instance> instances{{*mesh, *floor, transform({0, -3, -10}, {}, {20, 0.5f, 12})}};
    for (u32 fan = 0; fan < 3; ++fan) {
      for (u32 i = 0; i < 6; ++i) {
        auto place = [&](f32 when) {
          auto turn = around_z(when * static_cast<f32>(fan + 1) + static_cast<f32>(i) * 3.14159265f / 6);
          return transform({(static_cast<f32>(fan) - 1) * 5, 0.5f, -12}, turn, {2.2f, 0.05f, 0.05f});
        };
        Instance instance{*mesh, *blade, place(time)};
        instance.last_transform = place(last_time);
        instances.push_back(instance);
      }
    }
    last_time = time;
    latency.simulated();

    auto frame = device->begin_frame();
    if (!frame) {
      return fail_with("Frame", frame.error());
    }
    auto picture = frame->acquire(*swapchain);
    if (!picture) {
      return fail_with("Picture", picture.error());
    }
    if (*picture) {
      Scene scene{
        .camera = {.field_of_view = 0.8f},
        .instances = instances,
        .seconds = step,
        .render_scale = options.plain ? 1.0f : 0.5f,
        .cut = count == 0,
      };
      if (auto drawn = renderer->draw(*frame, scene, *picture); !drawn) {
        return fail_with("Draw", drawn.error());
      }
    }
    if (auto submitted = device->submit(std::move(*frame)); !submitted) {
      return fail_with("Submit", submitted.error());
    }
    between += generator && generator->active();
  }

  constexpr const char *methods[]{"nothing", "Anti-Lag 2", "Reflex"};
  std::printf(
    "%.1f frames drawn in a second, %llu of %llu with a picture in between\n",
    static_cast<f32>(count) / seconds(),
    between,
    count);
  std::printf(
    "Latency: %s. Upscaler: %s. Frame generation: %s.\n",
    methods[static_cast<u32>(latency.method())],
    upscaler ? upscaler->version().c_str() : "none",
    generator ? generator->version().c_str() : "none");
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
    } else if (argument == "--limit" && i + 1 < count) {
      options.limit = static_cast<u32>(std::strtoul(arguments[++i], nullptr, 10));
    } else if (argument == "--plain") {
      options.plain = true;
    } else if (argument == "--validation") {
      options.validation = true;
    } else {
      std::fprintf(stderr, "Unknown option %s\n", arguments[i]);
      return 2;
    }
  }
  return run(options);
}
