#include "support.hpp"
#include <windows.h>
#include <d3d12.h>

using namespace dazzle;
using namespace dazzle::test;

TEST_CASE("a lost device says so and a new one works")
{
  auto options = device_options();
  options.validation = false;
  auto device = Device::create(options);
  REQUIRE(device);
  if (!device) {
    return;
  }
  auto frame = device->begin_frame();
  REQUIRE(frame);
  if (!frame) {
    return;
  }
  static_cast<ID3D12Device5 *>(device->native_device())->RemoveDevice();
  auto target = device->create_texture({.width = 4, .height = 4, .target = true});
  if (target) {
    auto pass = frame->render({.name = "Draw", .colors = {{.texture = *target}}});
  }
  auto submitted = device->submit(std::move(*frame));
  REQUIRE_FALSE(submitted);
  CHECK(submitted.error() == Errc::device_lost);
  CHECK(device->lost());
  auto next = device->begin_frame();
  REQUIRE_FALSE(next);
  CHECK(next.error() == Errc::device_lost);

  auto early = Device::create(options);
  REQUIRE_FALSE(early);
  CHECK(early.error() == Errc::device_lost);
  device = fail(Errc::device_lost);
  device = Device::create(options);
  CHECK(device);
}
