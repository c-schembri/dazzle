#include "state.hpp"
#include <dazzle/gpu/swapchain.hpp>
#include <algorithm>
#include <ranges>

namespace dazzle {

namespace {

constexpr u32 picture_count = 3;

struct ColorMode {
  /// Of the swap chain, and of the textures that draw into it.
  DXGI_FORMAT native;
  Format format;
  DXGI_COLOR_SPACE_TYPE space;
};

ColorMode color_mode(ColorSpace space, bool convert_to_srgb)
{
  switch (space) {
  case ColorSpace::hdr10:
    return {DXGI_FORMAT_R10G10B10A2_UNORM, Format::rgb10a2_unorm, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020};
  case ColorSpace::linear:
    return {DXGI_FORMAT_R16G16B16A16_FLOAT, Format::rgba16_float, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709};
  default:
    return {
      DXGI_FORMAT_R8G8B8A8_UNORM,
      convert_to_srgb ? Format::rgba8_srgb : Format::rgba8_unorm,
      DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
    };
  }
}

} // namespace

struct Swapchain::Impl final : detail::Presenter {
  detail::DeviceState &device;
  HWND window;
  SwapchainOptions options;
  detail::ComPtr<IDXGISwapChain4> chain;
  HANDLE ready = nullptr;
  /// Those after one that failed hear of nothing else.
  i64 opened_hooks = 0;
  /// Signalled after each present, which is work of its own that no frame waits for.
  detail::ComPtr<ID3D12Fence> presented;
  u64 presents = 0;
  ColorMode mode{};
  std::vector<Texture> pictures;
  Texture acquired;
  u32 width = 0;
  u32 height = 0;
  bool occluded = false;

  Impl(detail::DeviceState &device, HWND window, const SwapchainOptions &options)
      : device(device), window(window), options(options)
  {
  }

  ~Impl() override
  {
    release();
    for (auto &hook : options.hooks | std::views::take(opened_hooks) | std::views::reverse) {
      if (hook.closing) {
        hook.closing(hook.context);
      }
    }
    chain.Reset();
    if (ready) {
      CloseHandle(ready);
    }
  }

  UINT flags() const
  {
    UINT flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    return device.capabilities.tearing ? flags | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : flags;
  }

  /// For overlays().
  List<Texture, 4> shown;

  Result<void> open();
  /// Let go of the pictures at once, which a swap chain wants before it changes.
  void release();
  Result<void> take_pictures();
  Result<void> resize(u32 next_width, u32 next_height);
  Result<void> present() override;

  Texture current() const override
  {
    return acquired;
  }

  std::span<const Texture> overlays() override
  {
    shown.clear();
    for (auto &hook : options.hooks) {
      if (auto texture = hook.overlay ? hook.overlay(hook.context) : Texture{}) {
        shown.push_back(texture);
      }
    }
    return {shown.data(), shown.size()};
  }
};

Result<void> Swapchain::Impl::open()
{
  mode = color_mode(options.color_space, options.convert_to_srgb);
  RECT area{};
  GetClientRect(window, &area);
  width = static_cast<u32>(std::max(1L, area.right));
  height = static_cast<u32>(std::max(1L, area.bottom));
  DXGI_SWAP_CHAIN_DESC1 desc{
    .Width = width,
    .Height = height,
    .Format = mode.native,
    .SampleDesc = {1, 0},
    .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
    .BufferCount = picture_count,
    .Scaling = DXGI_SCALING_NONE,
    .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
    .Flags = flags(),
  };
  auto fence = device.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&presented));
  if (auto result = device.checked(fence); !result) {
    return result;
  }
  detail::ComPtr<IDXGISwapChain1> first;
  auto *queue = device.queues[detail::graphics_queue].queue.Get();
  auto made = device.factory->CreateSwapChainForHwnd(queue, window, &desc, nullptr, nullptr, &first);
  if (auto result = device.checked(made); !result) {
    return result;
  }
  // Borderless windows do what Alt+Enter would.
  device.factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
  if (auto result = device.checked(first.As(&chain)); !result) {
    return result;
  }
  first.Reset();
  for (auto &hook : options.hooks) {
    if (hook.opened) {
      void *replaced = chain.Detach();
      auto opened = hook.opened(hook.context, &replaced, queue);
      chain.Attach(static_cast<IDXGISwapChain4 *>(replaced));
      if (!opened) {
        return opened;
      }
    }
    ++opened_hooks;
  }
  chain->SetMaximumFrameLatency(std::clamp(options.maximum_latency, 1u, 16u));
  ready = chain->GetFrameLatencyWaitableObject();
  return take_pictures();
}

void Swapchain::Impl::release()
{
  if (pictures.empty()) {
    return;
  }
  for (auto &queue : device.queues) {
    (void)device.wait_for(queue, queue.last);
  }
  // Without an event this blocks until the fence arrives, or until the device is lost.
  if (presents) {
    presented->SetEventOnCompletion(presents, nullptr);
  }
  for (auto &hook : options.hooks | std::views::take(opened_hooks)) {
    if (hook.pausing) {
      hook.pausing(hook.context);
    }
  }
  for (auto picture : pictures) {
    detail::TextureObject object;
    if (device.textures.remove(picture, object)) {
      device.free_views_now(std::span(&object.sampled, 1));
    }
  }
  pictures.clear();
  acquired = {};
}

Result<void> Swapchain::Impl::take_pictures()
{
  if (auto set = device.checked(chain->SetColorSpace1(mode.space)); !set) {
    return set;
  }
  for (u32 i = 0; i < picture_count; ++i) {
    detail::TextureObject object;
    object.desc = {.format = mode.format, .width = width, .height = height, .target = true, .name = "Window"};
    if (auto got = device.checked(chain->GetBuffer(i, IID_PPV_ARGS(&object.resource))); !got) {
      return got;
    }
    auto added = device.add_texture(std::move(object));
    if (!added) {
      return fail(added.error());
    }
    pictures.push_back(*added);
  }
  return {};
}

Result<void> Swapchain::Impl::resize(u32 next_width, u32 next_height)
{
  release();
  width = next_width;
  height = next_height;
  auto resized = device.checked(chain->ResizeBuffers(picture_count, width, height, mode.native, flags()));
  return resized ? take_pictures() : resized;
}

Result<void> Swapchain::Impl::present()
{
  if (!acquired) {
    return {};
  }
  acquired = {};
  for (auto &hook : options.hooks) {
    if (hook.before) {
      hook.before(hook.context);
    }
  }
  bool tear = !options.vsync && device.capabilities.tearing;
  auto result = chain->Present(options.vsync ? 1 : 0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
  occluded = result == DXGI_STATUS_OCCLUDED;
  auto *queue = device.queues[detail::graphics_queue].queue.Get();
  if (SUCCEEDED(queue->Signal(presented.Get(), presents + 1))) {
    ++presents;
  }
  for (auto &hook : options.hooks) {
    if (hook.after) {
      hook.after(hook.context);
    }
  }
  return device.checked(result);
}

Result<Swapchain> Swapchain::create(Device &device, void *window, const SwapchainOptions &options)
{
  auto impl = std::make_unique<Impl>(device.state(), static_cast<HWND>(window), options);
  if (auto opened = impl->open(); !opened) {
    return fail(opened.error());
  }
  return Swapchain(std::move(impl));
}

Swapchain::Swapchain(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

Swapchain::~Swapchain() = default;
Swapchain::Swapchain(Swapchain &&) noexcept = default;
Swapchain &Swapchain::operator=(Swapchain &&) noexcept = default;

void Swapchain::wait() const
{
  WaitForSingleObjectEx(impl_->ready, 100, TRUE);
}

void Swapchain::set_vsync(bool vsync) noexcept
{
  impl_->options.vsync = vsync;
}

Result<void> Swapchain::set_color_space(ColorSpace color_space)
{
  detail::require(!impl_->acquired, "The colour space cannot change in the middle of a frame");
  auto &impl = *impl_;
  impl.options.color_space = color_space;
  impl.mode = color_mode(color_space, impl.options.convert_to_srgb);
  return impl.resize(impl.width, impl.height);
}

ColorSpace Swapchain::color_space() const noexcept
{
  return impl_->options.color_space;
}

Format Swapchain::format() const noexcept
{
  return impl_->mode.format;
}

u32 Swapchain::width() const noexcept
{
  return impl_->width;
}

u32 Swapchain::height() const noexcept
{
  return impl_->height;
}

bool Swapchain::occluded() const noexcept
{
  return impl_->occluded;
}

DisplayInfo Swapchain::display() const
{
  // Settings of the display may have changed since the factory looked, so this asks a new one.
  detail::ComPtr<IDXGIFactory6> factory;
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) {
    return {};
  }
  auto monitor = MonitorFromWindow(impl_->window, MONITOR_DEFAULTTONEAREST);
  detail::ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
    detail::ComPtr<IDXGIOutput> output;
    for (UINT j = 0; adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++j) {
      detail::ComPtr<IDXGIOutput6> details;
      DXGI_OUTPUT_DESC1 desc{};
      if (FAILED(output.As(&details)) || FAILED(details->GetDesc1(&desc)) || desc.Monitor != monitor) {
        continue;
      }
      return {
        .hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
        .minimum_nits = desc.MinLuminance,
        .maximum_nits = desc.MaxLuminance,
        .maximum_full_screen_nits = desc.MaxFullFrameLuminance,
      };
    }
  }
  return {};
}

void *Swapchain::native_swapchain() const noexcept
{
  return impl_->chain.Get();
}

Result<Texture> Frame::acquire(Swapchain &swapchain)
{
  auto &impl = *swapchain.impl_;
  if (impl.acquired) {
    return impl.acquired;
  }
  RECT area{};
  GetClientRect(impl.window, &area);
  auto width = static_cast<u32>(area.right);
  auto height = static_cast<u32>(area.bottom);
  if (!width || !height) {
    return Texture{};
  }
  if (width != impl.width || height != impl.height || impl.pictures.empty()) {
    if (auto resized = impl.resize(width, height); !resized) {
      return fail(resized.error());
    }
  }
  impl.acquired = impl.pictures[impl.chain->GetCurrentBackBufferIndex()];
  state_->presents.push_back(&impl);
  return impl.acquired;
}

} // namespace dazzle
