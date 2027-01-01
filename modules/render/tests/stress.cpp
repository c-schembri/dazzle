#include "studio.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>

using namespace dazzle;
using namespace dazzle::test;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto step_time = 1s / 120.0;
constexpr u32 body_count = 500;

/// Everything that one step of the simulation wants drawn. Nobody changes it once it is published.
struct Snapshot {
  u64 step = 0;
  std::vector<Instance> instances;
};

/// Holds the newest snapshot. Neither side waits for the other for longer than it takes to copy a pointer.
class Newest {
public:
  void publish(std::shared_ptr<const Snapshot> snapshot)
  {
    std::scoped_lock lock(mutex_);
    snapshot_.swap(snapshot);
  }

  std::shared_ptr<const Snapshot> take() const
  {
    std::scoped_lock lock(mutex_);
    return snapshot_;
  }

private:
  mutable std::mutex mutex_;
  std::shared_ptr<const Snapshot> snapshot_;
};

Vec3 place_of(u64 step, u32 body)
{
  auto time = static_cast<f32>(step) / 120;
  auto i = static_cast<f32>(body);
  return {std::sin(i + time) * 8, std::cos(i * 1.7f + time) * 4, -20 + std::sin(i * 0.3f) * 8};
}

/// How long to keep going. Set DAZZLE_TEST_SECONDS for a long run.
Clock::duration run_time()
{
  auto *seconds = std::getenv("DAZZLE_TEST_SECONDS");
  return std::chrono::seconds(seconds ? std::max(4, std::atoi(seconds)) : 4);
}

} // namespace

TEST_CASE("simulation, loading and drawing run at once, and none holds up another")
{
  Studio studio(RendererOptions{.shadow_size = 512});
  auto shape = box();
  Newest newest;
  std::atomic<bool> stop = false;
  std::atomic<u64> steps = 0;
  std::atomic<u64> drawn = 0;
  std::atomic<u64> frames = 0;
  std::atomic<bool> pause_simulation = false;
  std::atomic<bool> simulation_paused = false;

  // Meshes go from the loading thread to the simulation, and back once no picture shows them any more.
  struct Old {
    Mesh mesh;
    u64 last_step = 0;
  };

  std::mutex exchange;
  Mesh offered;
  std::vector<Old> old;

  std::jthread simulation([&] {
    auto next = Clock::now();
    auto mesh = studio.cube;
    for (u64 step = 1; !stop; ++step) {
      if (pause_simulation) {
        simulation_paused = true;
        while (pause_simulation && !stop) {
          std::this_thread::sleep_for(1ms);
        }
        next = Clock::now();
      }
      {
        std::scoped_lock lock(exchange);
        if (offered) {
          old.push_back({mesh, step - 1});
          mesh = std::exchange(offered, {});
        }
      }
      auto snapshot = std::make_shared<Snapshot>();
      snapshot->step = step;
      for (u32 i = 0; i < body_count; ++i) {
        Vec3 size{0.3f, 0.3f, 0.3f};
        snapshot->instances.push_back({
          .mesh = mesh,
          .material = studio.white,
          .transform = transform(place_of(step, i), {}, size),
          .last_transform = transform(place_of(step - 1, i), {}, size),
        });
      }
      newest.publish(std::move(snapshot));
      steps = step;
      next += std::chrono::duration_cast<Clock::duration>(step_time);
      std::this_thread::sleep_until(next);
    }
  });

  u32 loaded = 0;
  u32 failed = 0;
  std::jthread loading([&] {
    while (!stop) {
      auto made = studio.renderer().create_mesh({.vertices = shape.vertices, .indices = shape.indices});
      std::vector<Mesh> gone;
      {
        std::scoped_lock lock(exchange);
        if (made && !offered) {
          offered = *made;
          ++loaded;
        } else if (made) {
          gone.push_back(*made);
        } else {
          ++failed;
        }
        std::erase_if(old, [&](const Old &entry) {
          bool unused = drawn > entry.last_step && entry.mesh != studio.cube;
          if (unused) {
            gone.push_back(entry.mesh);
          }
          return unused;
        });
      }
      for (auto mesh : gone) {
        studio.renderer().destroy(mesh);
      }
      std::this_thread::sleep_for(5ms);
    }
  });

  u32 torn = 0;
  u32 backwards = 0;
  auto draw = [&] {
    auto snapshot = newest.take();
    if (!snapshot) {
      return;
    }
    auto expected = place_of(snapshot->step, body_count - 1);
    auto last = snapshot->instances.back().transform;
    torn += transform(expected, {}, {0.3f, 0.3f, 0.3f}) != last;
    backwards += snapshot->step < drawn;
    auto frame = studio.device->begin_frame();
    REQUIRE(frame);
    if (!frame) {
      return;
    }
    Scene scene{.camera = {.field_of_view = 1}, .instances = snapshot->instances};
    CHECK(studio.renderer().draw(*frame, scene, studio.target));
    CHECK(studio.device->submit(std::move(*frame)));
    drawn = snapshot->step;
    ++frames;
  };
  auto draw_for = [&](Clock::duration time) {
    for (auto end = Clock::now() + time; Clock::now() < end;) {
      draw();
    }
  };

  draw_for(1s);
  // Slow machines need longer until every frame in flight has all of its memory.
  for (auto end = Clock::now() + 20s; frames < 8 && Clock::now() < end;) {
    draw();
  }
  auto memory = studio.device->memory().used;

  // The simulation goes on at its own pace while nothing is drawn.
  auto before = steps.load();
  auto start = Clock::now();
  std::this_thread::sleep_for(500ms);
  auto wanted = (Clock::now() - start) / step_time;
  auto made = static_cast<f64>(steps - before);
  CHECK(made > wanted * 0.8);

  // Drawing goes on while the simulation is stuck in a step.
  pause_simulation = true;
  while (!simulation_paused) {
    std::this_thread::yield();
  }
  auto frames_before = frames.load();
  auto stuck_at = steps.load();
  draw_for(300ms);
  // Slow machines need longer for a few pictures.
  for (auto end = Clock::now() + 20s; frames <= frames_before + 2 && Clock::now() < end;) {
    draw();
  }
  CHECK(frames > frames_before + 2);
  CHECK(steps == stuck_at);
  pause_simulation = false;

  draw_for(run_time() - 2s);
  stop = true;
  simulation.join();
  loading.join();
  CHECK(torn == 0);
  CHECK(backwards == 0);
  CHECK(failed == 0);
  CHECK(loaded > 20);
  CHECK(studio.device->wait_idle());
  draw();
  CHECK(studio.renderer().stats().instances == body_count);
  // Nothing piles up.
  CHECK(studio.device->memory().used < memory + (u64{32} << 20));
  MESSAGE(frames.load() << " frames, " << steps.load() << " steps, " << loaded << " meshes");
}
