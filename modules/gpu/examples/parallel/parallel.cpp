// Simulation and drawing that never wait for each other.
//
// The window has its own thread. The simulation runs 50 steps a second on another and publishes a snapshot of every
// step. Drawing blends the newest two snapshots, so it is smooth at any frame rate, even if a step takes too long.
// Press space to make the simulation stall on purpose, and Escape to leave.
#include <dazzle/gpu.hpp>
#include <dazzle/log.hpp>
#include <dazzle/window.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <mutex>
#include <string_view>
#include <thread>

using namespace dazzle;

namespace {

constexpr u32 cube_count = 4000;
constexpr i64 step_ns = 20'000'000;

struct Cube {
  f32 x = 0;
  f32 y = 0;
  f32 z = 0;
  f32 size = 0.3f;
  f32 rotation[4] = {0, 0, 0, 1};
  f32 color[4] = {1, 1, 1, 1};
};

// What the simulation tells the renderer about one moment. Never changed after it was published.
struct Snapshot {
  i64 time = 0;
  std::vector<Cube> cubes;
};

class Snapshots {
public:
  void publish(Snapshot snapshot)
  {
    auto next = std::make_shared<const Snapshot>(std::move(snapshot));
    std::scoped_lock lock(mutex_);
    previous_ = std::exchange(newest_, std::move(next));
  }

  struct Pair {
    std::shared_ptr<const Snapshot> previous;
    std::shared_ptr<const Snapshot> newest;
  };

  Pair read() const
  {
    std::scoped_lock lock(mutex_);
    return {previous_, newest_};
  }

private:
  mutable std::mutex mutex_;
  std::shared_ptr<const Snapshot> previous_;
  std::shared_ptr<const Snapshot> newest_;
};

// Stands in for a physics library: cubes that orbit and tumble.
Snapshot simulate(u64 step)
{
  Snapshot snapshot{.time = time_ns()};
  snapshot.cubes.resize(cube_count);
  auto seconds = static_cast<f32>(step) * 0.02f;
  for (u32 i = 0; i < cube_count; ++i) {
    auto part = static_cast<f32>(i) / cube_count;
    auto radius = 4 + 14 * part;
    auto angle = part * 300 + seconds * 3 / std::sqrt(radius);
    auto half = seconds * (0.5f + part) / 2;
    auto &cube = snapshot.cubes[i];
    cube.x = std::cos(angle) * radius;
    cube.y = std::sin(part * 91 + seconds) * 1.5f;
    cube.z = std::sin(angle) * radius;
    cube.rotation[0] = std::sin(half) * 0.6f;
    cube.rotation[1] = std::sin(half) * 0.8f;
    cube.rotation[3] = std::cos(half);
    cube.color[0] = 0.5f + 0.5f * std::cos(part * 6.3f);
    cube.color[1] = 0.5f + 0.5f * std::cos(part * 6.3f + 2);
    cube.color[2] = 0.5f + 0.5f * std::cos(part * 6.3f + 4);
  }
  return snapshot;
}

std::vector<Cube> blend(const Snapshots::Pair &pair)
{
  auto cubes = pair.newest->cubes;
  if (!pair.previous) {
    return cubes;
  }
  // Show the moment one step ago, which lies between the two snapshots.
  auto amount = std::clamp(static_cast<f32>(time_ns() - pair.newest->time) / step_ns, 0.0f, 1.0f);
  auto mix = [&](f32 from, f32 &to) {
    to = from + (to - from) * amount;
  };
  for (std::size_t i = 0; i < cubes.size(); ++i) {
    auto &from = pair.previous->cubes[i];
    auto &to = cubes[i];
    mix(from.x, to.x);
    mix(from.y, to.y);
    mix(from.z, to.z);
    f32 length = 0;
    for (u32 j = 0; j < 4; ++j) {
      mix(from.rotation[j], to.rotation[j]);
      length += to.rotation[j] * to.rotation[j];
    }
    for (auto &part : to.rotation) {
      part /= std::sqrt(length);
    }
  }
  return cubes;
}

struct View {
  f32 projection[16]{};
  u32 cubes = 0;
};

// Looks at the middle from above, with depth reversed: 1 near and 0 infinitely far away.
View camera(f32 aspect)
{
  constexpr f32 near_plane = 0.1f;
  constexpr f32 distance = 26;
  constexpr f32 tilt = 0.5f;
  auto zoom = 1 / std::tan(0.5f);
  auto sine = std::sin(tilt);
  auto cosine = std::cos(tilt);
  return {
    .projection = {
      // Column by column, as HLSL reads it.
      zoom / aspect,
      0,
      0,
      0,
      0,
      zoom * cosine,
      0,
      -sine,
      0,
      -zoom * sine,
      0,
      -cosine,
      0,
      0,
      near_plane,
      distance,
    }};
}

struct Arguments {
  u32 frames = 0;
  bool validation = false;
  std::string screenshot;
};

Result<void> run(const Arguments &arguments)
{
  ThreadPool threads;
  auto window = Window::create({.title = "Dazzle: simulation and drawing in parallel"});
  if (!window) {
    return fail(window.error());
  }
  auto device = Device::create({.validation = arguments.validation, .workers = threads.workers()});
  if (!device) {
    return fail(device.error());
  }
  auto swapchain = Swapchain::create(*device, window->native_handle());
  if (!swapchain) {
    return fail(swapchain.error());
  }
  auto vertex = Shader::load("CubeVS");
  auto pixel = Shader::load("CubePS");
  if (!vertex || !pixel) {
    return fail(Errc::not_found);
  }
  auto pipeline = device->create_pipeline(
    GraphicsPipelineDesc{
      .vertex = *vertex,
      .pixel = *pixel,
      .colors = {{swapchain->format()}},
      .depth = Format::d32_float,
      .name = "Cubes",
    });
  if (!pipeline) {
    return fail(pipeline.error());
  }

  Snapshots snapshots;
  snapshots.publish(simulate(0));
  std::atomic<bool> running = true;
  std::atomic<bool> stall = false;
  std::thread simulation([&] {
    auto next = std::chrono::steady_clock::now();
    for (u64 step = 1; running; ++step) {
      snapshots.publish(simulate(step));
      if (stall.exchange(false)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
      }
      next = std::max(next + std::chrono::nanoseconds(step_ns), std::chrono::steady_clock::now());
      std::this_thread::sleep_until(next);
    }
  });

  InputState input;
  Result<void> result;
  Readback screenshot;
  auto frames = arguments.frames;
  i64 last_title = 0;
  f64 slowest = 0;
  auto last_frame = time_ns();
  for (u32 i = 0; result && (!frames || i < frames); ++i) {
    swapchain->wait();
    input.begin_frame();
    bool close = false;
    for (auto &event : window->take_events()) {
      input.add(event);
      close |= event.type == EventType::close;
    }
    if (close || input.pressed(Key::escape)) {
      break;
    }
    if (input.pressed(Key::space)) {
      stall = true;
    }

    auto frame = device->begin_frame();
    if (!frame) {
      result = fail(frame.error());
      break;
    }
    auto picture = frame->acquire(*swapchain);
    if (!picture) {
      result = fail(picture.error());
      break;
    }
    if (*picture) {
      auto width = swapchain->width();
      auto height = swapchain->height();
      auto depth = frame->temporary({.format = Format::d32_float, .width = width, .height = height});
      if (!depth) {
        result = fail(depth.error());
        break;
      }
      auto cubes = blend(snapshots.read());
      auto view = camera(static_cast<f32>(width) / static_cast<f32>(height));
      view.cubes = frame->structured(std::span<const Cube>(cubes));
      {
        auto pass = frame->render({
          .name = "Cubes",
          .colors = {{.texture = *picture, .clear = {0.01f, 0.01f, 0.02f, 1}}},
          .depth = {.texture = *depth},
        });
        if (pass.bind(*pipeline)) {
          pass.constants(view);
          pass.draw(36, cube_count);
        }
      }
      if (!arguments.screenshot.empty() && i + 1 == frames) {
        screenshot = frame->read_back(*picture);
      }
    }
    result = device->submit(std::move(*frame));

    auto now = time_ns();
    slowest = std::max(slowest, static_cast<f64>(now - last_frame) / 1e6);
    last_frame = now;
    if (now - last_title > 500'000'000) {
      last_title = now;
      auto timings = device->timings();
      auto gpu = timings.empty() ? 0 : timings.front().gpu_ms;
      window->set_title(std::format("Dazzle: GPU {:.2f} ms, slowest frame {:.1f} ms. Space stalls it", gpu, slowest));
      slowest = 0;
    }
  }
  running = false;
  simulation.join();
  if (screenshot.id && device->wait_idle()) {
    if (auto pixels = device->read(screenshot)) {
      result = save_png(arguments.screenshot, *pixels, swapchain->width(), swapchain->height());
    }
  }
  if (arguments.validation && device->validation_errors()) {
    return fail(Errc::invalid_argument);
  }
  return result;
}

} // namespace

// Arguments for automatic checks: --frames N stops after N frames, --screenshot FILE keeps the last of them, and
// --validation turns on the debug layer.
int main(int count, char **values)
{
  Arguments arguments;
  for (int i = 1; i < count; ++i) {
    std::string_view argument = values[i];
    if (argument == "--validation") {
      arguments.validation = true;
    } else if (argument == "--frames" && i + 1 < count) {
      arguments.frames = static_cast<u32>(std::atoi(values[++i]));
    } else if (argument == "--screenshot" && i + 1 < count) {
      arguments.screenshot = values[++i];
    }
  }
  if (auto result = run(arguments); !result) {
    log(LogLevel::error, result.error().message());
    return 1;
  }
  return 0;
}
