#include "support.hpp"
#include <dazzle/window.hpp>
#include <string>

using namespace dazzle;
using namespace dazzle::test;

TEST_CASE("libraries take part in presenting")
{
  struct Spy {
    std::string *calls;
    char name;
    Texture overlay;
    void *chain = nullptr;
  };

  auto hook = [](Spy &spy) {
    return PresentHook{
      .opened = [](void *context, void **swapchain, void *queue) -> Result<void> {
        auto &spy = *static_cast<Spy *>(context);
        *spy.calls += {spy.name, 'o', ' '};
        CHECK(*swapchain);
        CHECK(queue);
        spy.chain = *swapchain;
        return {};
      },
      .pausing =
        [](void *context) {
          auto &spy = *static_cast<Spy *>(context);
          *spy.calls += {spy.name, 'p', ' '};
        },
      .closing =
        [](void *context) {
          auto &spy = *static_cast<Spy *>(context);
          *spy.calls += {spy.name, 'c', ' '};
        },
      .before =
        [](void *context) {
          auto &spy = *static_cast<Spy *>(context);
          *spy.calls += {spy.name, '<', ' '};
        },
      .after =
        [](void *context) {
          auto &spy = *static_cast<Spy *>(context);
          *spy.calls += {spy.name, '>', ' '};
        },
      .overlay =
        [](void *context) {
          return static_cast<Spy *>(context)->overlay;
        },
      .context = &spy,
    };
  };

  auto window = Window::create({.title = "Dazzle test", .width = 320, .height = 200, .visible = false});
  REQUIRE(window);
  if (!window) {
    return;
  }
  TestDevice device;
  std::string calls;
  Spy first{&calls, 'a', {}};
  Spy second{&calls, 'b', device.target(320, 200)};
  {
    auto swapchain = Swapchain::create(
      *device,
      window->native_handle(),
      {.vsync = false, .hooks = {hook(first), hook(second), PresentHook{}}});
    REQUIRE(swapchain);
    if (!swapchain) {
      return;
    }
    CHECK(first.chain == swapchain->native_swapchain());
    for (u32 i = 0; i < 2; ++i) {
      device.frame([&](Frame &frame) {
        auto picture = frame.acquire(*swapchain);
        REQUIRE(picture);
        for (auto texture : {second.overlay, picture.value_or(Texture{})}) {
          auto pass = frame.render({.name = "Clear", .colors = {{.texture = texture}}});
        }
      });
    }
    // Frames that show nothing present nothing.
    device.frame([](Frame &) {
    });
  }
  CHECK(calls == "ao bo a< b< a> b> a< b< a> b> ap bp bc ac ");

  // A library that gives up keeps the swap chain from being made.
  calls.clear();
  auto broken = hook(first);
  broken.opened = [](void *, void **, void *) -> Result<void> {
    return fail(Errc::unsupported_feature);
  };
  auto failed = Swapchain::create(*device, window->native_handle(), {.hooks = {hook(second), broken, hook(first)}});
  CHECK(failed.error() == Errc::unsupported_feature);
  // Nothing was shown yet, so there is nothing to pause.
  CHECK(calls == "bo bc ");
  CHECK(Swapchain::create(*device, window->native_handle()));
}
