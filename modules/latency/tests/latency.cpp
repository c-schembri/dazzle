#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "support.hpp"
#include <dazzle/latency.hpp>
#include <dazzle/window.hpp>
#include <chrono>

using namespace dazzle;
using namespace dazzle::test;

TEST_CASE("frames run with every option of the driver")
{
  auto window = Window::create({.title = "Dazzle test", .width = 320, .height = 200, .visible = false});
  REQUIRE(window);
  if (!window) {
    return;
  }
  TestDevice device;
  LatencyReducer latency(*device);
  auto method = latency.method();
  MESSAGE("The method of this card is number " << static_cast<u32>(method));
  if (std::getenv("DAZZLE_TEST_SOFTWARE")) {
    CHECK(method == LatencyMethod::none);
  }
  auto swapchain = Swapchain::create(*device, window->native_handle(), {.vsync = false, .hooks = {latency.hook()}});
  REQUIRE(swapchain);
  if (!swapchain) {
    return;
  }
  // WARP may have to share a few cores with other tests.
  auto limit = std::chrono::seconds(std::getenv("DAZZLE_TEST_SOFTWARE") ? 200 : 20);
  auto run = [&](u32 frames) {
    auto start = std::chrono::steady_clock::now();
    for (u32 i = 0; i < frames; ++i) {
      latency.wait();
      if (i % 2) {
        latency.simulated();
      }
      device.frame([&](Frame &frame) {
        auto picture = frame.acquire(*swapchain);
        REQUIRE(picture);
        auto pass = frame.render({.name = "Clear", .colors = {{.texture = picture.value_or(Texture{})}}});
      });
    }
    // Nothing waits forever.
    CHECK(std::chrono::steady_clock::now() - start < limit);
  };
  run(60);
  latency.configure({.maximum_fps = 50});
  // Drivers pace only windows that people look at, so a hidden one cannot show whether the limit holds.
  run(50);
  latency.configure({.enabled = false});
  run(50);
  // It may move while the swap chain calls it.
  auto moved = std::move(latency);
  CHECK(moved.method() == method);
}
