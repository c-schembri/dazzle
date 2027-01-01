#pragma once

#include <dazzle/gpu/device.hpp>

namespace dazzle {

enum class ColorSpace : u8 {
  /// Ordinary displays.
  srgb,
  /// HDR10: the ST 2084 curve with Rec. 2020 colours. Takes rgb10a2_unorm.
  hdr10,
  /// Linear light where 1 is 80 nits and values may go beyond. Takes rgba16_float.
  linear,
};

/// Lets a library take part in presenting, such as to add pictures in between or to shorten the delay. Every function
/// may be missing. All of them run on the thread that uses the Swapchain, and the context must outlive it.
struct PresentHook {
  /// A swap chain was made. A library may put its own in the place of the IDXGISwapChain4, and then owns the old one.
  /// Nothing else holds a reference to either. The queue is the ID3D12CommandQueue that presents.
  Result<void> (*opened)(void *context, void **swapchain, void *queue) = nullptr;
  /// The size is about to change, or the swap chain to close. Finish whatever still uses its pictures.
  void (*pausing)(void *context) = nullptr;
  /// The swap chain goes away as soon as this returns. Only for those that opened() let through.
  void (*closing)(void *context) = nullptr;
  /// Around each present. All work of the frame was handed to the GPU before.
  void (*before)(void *context) = nullptr;
  void (*after)(void *context) = nullptr;
  /// A texture that the library reads in before(), or none. Shaders may sample it then.
  Texture (*overlay)(void *context) = nullptr;
  void *context = nullptr;
};

struct SwapchainOptions {
  ColorSpace color_space = ColorSpace::srgb;
  /// With srgb, let the hardware convert linear light when drawing. Turn off if the shader does it.
  bool convert_to_srgb = true;
  /// Wait for the display. Without it, pictures may tear.
  bool vsync = true;
  /// Pictures that may wait for the display. One gives the shortest delay.
  u32 maximum_latency = 1;
  /// Called in this order, and for closing in the opposite one.
  std::vector<PresentHook> hooks;
};

/// What the display under the window can show.
struct DisplayInfo {
  bool hdr = false;
  f32 minimum_nits = 0;
  f32 maximum_nits = 80;
  f32 maximum_full_screen_nits = 80;
};

/// The pictures of one window. Use it on the thread of the Frame. It must go before its Device and its window.
class Swapchain {
public:
  /// Takes the HWND, as from Window::native_handle().
  static Result<Swapchain> create(Device &device, void *window, const SwapchainOptions &options = {});
  ~Swapchain();
  Swapchain(Swapchain &&) noexcept;
  Swapchain &operator=(Swapchain &&) noexcept;

  /// Sleep until the next picture is worth starting, then read input and build the frame. This keeps the delay between
  /// input and display short. Gives up after a tenth of a second, as happens when nobody can see the window.
  void wait() const;

  void set_vsync(bool vsync) noexcept;
  Result<void> set_color_space(ColorSpace color_space);
  ColorSpace color_space() const noexcept;
  /// Format of the textures from Frame::acquire(), for pipelines.
  Format format() const noexcept;
  u32 width() const noexcept;
  u32 height() const noexcept;
  /// The last picture was not visible. Draw less often until this changes.
  bool occluded() const noexcept;
  DisplayInfo display() const;

  /// The IDXGISwapChain4, which may be that of a PresentHook.
  void *native_swapchain() const noexcept;

private:
  friend class Frame;
  struct Impl;
  explicit Swapchain(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
