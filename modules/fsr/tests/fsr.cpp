#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "library.hpp"
#include "studio.hpp"
#include <dazzle/fsr.hpp>
#include <dazzle/latency.hpp>
#include <dazzle/window.hpp>
#include <cstdlib>
#include <thread>
#include <wrl/client.h>

using namespace dazzle;
using namespace dazzle::test;

namespace {

/// WARP is always the same, so nothing may be missing there.
bool must_work()
{
  return std::getenv("DAZZLE_TEST_SOFTWARE") != nullptr;
}

/// Mean difference of two pictures, from 0 to 255.
f32 difference(const Picture &a, const Picture &b)
{
  f64 sum = 0;
  for (u32 i = 0; i < a.pixels.size(); ++i) {
    for (u32 channel = 0; channel < 3; ++channel) {
      auto shift = channel * 8;
      sum += std::abs(static_cast<i32>(a.pixels[i] >> shift & 255) - static_cast<i32>(b.pixels[i] >> shift & 255));
    }
  }
  return static_cast<f32>(sum / (static_cast<f64>(a.pixels.size()) * 3));
}

} // namespace

TEST_CASE("the libraries of AMD load")
{
  CHECK(detail::FsrLibrary::load());
}

TEST_CASE("the upscaler makes sharp pictures of few pixels")
{
  auto options = Studio::plain;
  options.antialiasing = true;
  std::optional<FsrUpscaler> upscaler;
  Studio truth(options);
  // Both need the device of the other, so the hook finds the upscaler later.
  options.upscaler = {
    .record =
      [](void *context, ComputePass &pass, const UpscaleInput &input) {
        auto &found = *static_cast<std::optional<FsrUpscaler> *>(context);
        if (found) {
          auto hook = found->hook();
          hook.record(hook.context, pass, input);
        }
      },
    .context = &upscaler,
  };
  Studio studio(options);
  auto made = FsrUpscaler::create(*studio.device, {.sharpness = 0.2f});
  if (!made) {
    CHECK(made.error() == Errc::unsupported_feature);
    MESSAGE("This card has no FSR");
    CHECK_FALSE(must_work());
    return;
  }
  upscaler = std::move(*made);

  // Thin bars in all directions, which so few pixels cannot show in one picture.
  auto render = [&](Studio &in, f32 scale, bool moves, f32 sky) {
    std::vector<Instance> instances{{in.cube, in.white, transform({0, -2, -10}, {}, {8, 1, 8})}};
    for (u32 i = 0; i < 24; ++i) {
      auto angle = static_cast<f32>(i) * 0.2618f;
      Quat turn{0, 0, std::sin(angle / 2), std::cos(angle / 2)};
      instances.push_back({in.cube, in.white, transform(rotate(turn, {2.2f, 0, -8}), turn, {1.2f, 0.05f, 0.05f})});
    }
    Scene scene{
      .camera = {.field_of_view = 1},
      .instances = instances,
      .sun = {.direction = {0.3f, 1, 1}, .intensity = 4},
      .sky = {{sky, sky, sky}, {sky, sky, sky}, {sky, sky, sky}},
      .render_scale = scale,
    };
    Picture picture;
    for (u32 i = 0; i < 48; ++i) {
      scene.camera.position.x = moves ? 0.02f * static_cast<f32>(47 - i) : 0;
      scene.cut = i == 0;
      picture = in.draw(scene);
    }
    return picture;
  };
  // Black around thin bars is harder than anything else.
  for (f32 sky : {0.3f, 0.0f}) {
    auto expected = render(truth, 1, false, sky);
    auto still = difference(render(studio, 0.5f, false, sky), expected);
    auto moving = difference(render(studio, 0.5f, true, sky), expected);
    MESSAGE("FSR " << upscaler->version() << " is off by " << still << ", and by " << moving << " after moving");
    CHECK(still < (sky > 0 ? 1.5f : 3.5f));
    CHECK(moving < (sky > 0 ? 1.5f : 3.5f));
  }
  CHECK_FALSE(upscaler->version().empty());
  upscaler.reset();
}

namespace {

/// Copies what the library makes, so that the test can look at it.
struct Peek {
  PfnFfxDispatch real = nullptr;
  ID3D12Device *device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> copy;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
  u32 made = 0;
};

Peek peek;

ffxReturnCode_t peek_dispatch(ffxContext *context, const ffxDispatchDescHeader *header)
{
  auto code = peek.real(context, header);
  if (header->type != FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION) {
    return code;
  }
  ++peek.made;
  auto &desc = *reinterpret_cast<const ffxDispatchDescFrameGeneration *>(header);
  auto *list = static_cast<ID3D12GraphicsCommandList *>(desc.commandList);
  auto *output = static_cast<ID3D12Resource *>(desc.outputs[0].resource);
  auto about = output->GetDesc();
  u64 size = 0;
  peek.device->GetCopyableFootprints(&about, 0, 1, 0, &peek.layout, nullptr, nullptr, &size);
  if (!peek.copy) {
    D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC buffer{
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = size,
      .Height = 1,
      .DepthOrArraySize = 1,
      .MipLevels = 1,
      .SampleDesc = {1, 0},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    peek.device->CreateCommittedResource(
      &heap,
      D3D12_HEAP_FLAG_NONE,
      &buffer,
      D3D12_RESOURCE_STATE_COPY_DEST,
      nullptr,
      IID_PPV_ARGS(&peek.copy));
  }
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
  barrier.Transition = {
    output,
    D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
    D3D12_RESOURCE_STATE_COPY_SOURCE,
  };
  list->ResourceBarrier(1, &barrier);
  D3D12_TEXTURE_COPY_LOCATION to{.pResource = peek.copy.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  to.PlacedFootprint = peek.layout;
  D3D12_TEXTURE_COPY_LOCATION from{.pResource = output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  list->ResourceBarrier(1, &barrier);
  return code;
}

/// Centre of everything bright, from 0 to 1 across the picture.
f32 bright_centre()
{
  void *data = nullptr;
  if (!peek.copy || FAILED(peek.copy->Map(0, nullptr, &data))) {
    return -1;
  }
  f64 sum = 0;
  f64 weight = 0;
  auto &about = peek.layout.Footprint;
  for (u32 y = 0; y < about.Height; ++y) {
    for (u32 x = 0; x < about.Width; ++x) {
      auto value = static_cast<const u8 *>(data)[u64{y} * about.RowPitch + x * 4 + 1];
      if (value > 60) {
        sum += x + 0.5;
        weight += 1;
      }
    }
  }
  peek.copy->Unmap(0, nullptr);
  return weight > 0 ? static_cast<f32>(sum / weight / about.Width) : -1;
}

} // namespace

TEST_CASE("the frame generator shows pictures in between")
{
  constexpr u32 width = 640;
  constexpr u32 height = 360;
  auto window = Window::create({.title = "Dazzle test", .width = width, .height = height, .visible = false});
  REQUIRE(window);
  if (!window) {
    return;
  }
  TestDevice device;
  auto made = FsrFrameGenerator::create(*device);
  if (!made) {
    CHECK(made.error() == Errc::unsupported_feature);
    MESSAGE("This card has no frame generation");
    CHECK_FALSE(must_work());
    return;
  }
  auto &generator = *made;
  auto *library = detail::FsrLibrary::load();
  peek = {.real = library->dispatch, .device = static_cast<ID3D12Device *>(device->native_device())};
  library->dispatch = peek_dispatch;
  {
    LatencyReducer latency(*device);
    auto swapchain = Swapchain::create(
      *device,
      window->native_handle(),
      {.vsync = false, .hooks = {generator.present_hook(), latency.hook()}});
    auto options = Studio::plain;
    options.antialiasing = true;
    options.frame_generator = generator.hook();
    auto renderer = Renderer::create(*device, options);
    REQUIRE(swapchain);
    REQUIRE(renderer);
    if (!swapchain || !renderer) {
      return;
    }
    auto shape = box();
    auto cube = renderer->create_mesh({.vertices = shape.vertices, .indices = shape.indices});
    auto glow = renderer->create_material({.color = {0, 0, 0, 1}, .emission = {1, 1, 1}});
    auto overlay = device.target(width, height, {.format = Format::rgba8_unorm});
    REQUIRE(cube);
    REQUIRE(glow);

    // A cube that wanders to the right.
    auto place = [](u32 i) {
      return -2.5f + 0.12f * static_cast<f32>(i);
    };
    auto run = [&](u32 frames, bool scene_too) {
      for (u32 i = 0; i < frames; ++i) {
        swapchain->wait();
        latency.wait();
        auto frame = device->begin_frame();
        REQUIRE(frame);
        auto picture = frame->acquire(*swapchain);
        REQUIRE(picture);
        if (!frame || !picture) {
          return;
        }
        Instance instance{*cube, *glow, transform({place(i), 0, -8})};
        instance.last_transform = transform({place(i ? i - 1 : 0), 0, -8});
        Scene scene{
          .camera = {.field_of_view = 0.7f},
          .instances = std::span(&instance, 1),
          .sun = {.intensity = 0, .shadows = false},
          .sky = {black, black, black},
          .cut = i == 0,
        };
        if (scene_too) {
          CHECK(renderer->draw(*frame, scene, *picture));
        } else {
          auto pass = frame->render({.name = "Menu", .colors = {{.texture = *picture}}});
        }
        {
          auto pass = frame->render({.name = "Overlay", .colors = {{.texture = overlay}}});
        }
        CHECK(device->submit(std::move(*frame)));
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
      }
    };
    constexpr u32 frames = 24;
    run(frames, true);
    // The library works on the same queue after the frame, so only work behind that shows that it is done.
    device.frame([&](Frame &frame) {
      auto pass = frame.render({.name = "Behind", .colors = {{.texture = overlay}}});
    });
    CHECK(generator.active());
    MESSAGE("FSR frame generation " << generator.version() << " made " << peek.made << " pictures");
    CHECK(peek.made > frames / 2);
    // Halfway between the last two.
    auto camera_width = 2 * std::tan(0.35f) * 7 * width / height;
    auto at = [&](f32 x) {
      return 0.5f + x / camera_width;
    };
    auto centre = bright_centre();
    MESSAGE("The cube is at " << centre << " between " << at(place(frames - 2)) << " and " << at(place(frames - 1)));
    CHECK(centre > at(place(frames - 2) + 0.02f));
    CHECK(centre < at(place(frames - 1) - 0.02f));

    // Menus without a scene, an overlay, another size, and turning it off and on.
    run(4, false);
    CHECK_FALSE(generator.active());
    generator.set_overlay(overlay);
    run(6, true);
    CHECK(generator.active());
    generator.set_overlay({});
    window->set_size(500, 300);
    for (u32 i = 0; i < 100 && swapchain->width() == width; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      run(1, true);
    }
    run(4, true);
    CHECK(swapchain->width() != width);
    CHECK(generator.active());
    generator.set_enabled(false);
    run(4, true);
    CHECK_FALSE(generator.active());
    auto before = peek.made;
    run(2, true);
    CHECK(peek.made == before);
    generator.set_enabled(true);
    run(4, true);
    CHECK(generator.active());
  }
  CHECK(device->wait_idle());
  peek.copy.Reset();
  library->dispatch = peek.real;
}
