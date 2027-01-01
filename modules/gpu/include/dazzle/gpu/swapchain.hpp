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

struct SwapchainOptions {
  ColorSpace color_space = ColorSpace::srgb;
  /// With srgb, let the hardware convert linear light when drawing. Turn off if the shader does it.
  bool convert_to_srgb = true;
  /// Wait for the display. Without it, pictures may tear.
  bool vsync = true;
  /// Pictures that may wait for the display. One gives the shortest delay.
  u32 maximum_latency = 1;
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

private:
  friend class Frame;
  struct Impl;
  explicit Swapchain(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
