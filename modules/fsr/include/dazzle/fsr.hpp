#pragma once

#include <dazzle/render.hpp>
#include <string>

namespace dazzle {

struct FsrUpscalerOptions {
  /// From 0 to 1.
  f32 sharpness = 0;
};

/// AMD FSR for RendererOptions::upscaler. Works on cards of every maker, and best on those whose driver brings a newer
/// version.
///
/// Use it on the thread that draws. It must outlive the Renderer, and go before the Device.
class FsrUpscaler {
public:
  /// Fails with Errc::unsupported_feature if the card or the libraries of AMD are missing something. They belong next
  /// to the program, where dazzle_deploy(<target> FSR) puts them.
  static Result<FsrUpscaler> create(Device &device, const FsrUpscalerOptions &options = {});
  /// Waits for the GPU.
  ~FsrUpscaler();
  FsrUpscaler(FsrUpscaler &&) noexcept;
  FsrUpscaler &operator=(FsrUpscaler &&) noexcept;

  Upscaler hook() noexcept;
  void set_sharpness(f32 sharpness) noexcept;
  /// Which one runs, such as "4.1.2". Empty before the first picture.
  const std::string &version() const noexcept;

private:
  struct Impl;
  explicit FsrUpscaler(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

struct FsrFrameGeneratorOptions {
  bool enabled = true;
  /// Make the pictures while the next frame is drawn already. Faster on some cards, and takes more memory.
  bool async_compute = false;
};

/// Shows one more picture between every two that a Renderer draws, made by AMD FSR. Motion looks smoother, but input
/// does not arrive any sooner, so it needs at least 60 drawn pictures in a second to feel good, and a LatencyReducer
/// helps.
///
/// Its libraries start two threads, one of which uses much of a processor core for exact timing. Use it on the thread
/// that draws. It must outlive the Renderer and the Swapchain, and go before the Device.
class FsrFrameGenerator {
public:
  /// Fails like FsrUpscaler::create().
  static Result<FsrFrameGenerator> create(Device &device, const FsrFrameGeneratorOptions &options = {});
  /// Waits for the GPU.
  ~FsrFrameGenerator();
  FsrFrameGenerator(FsrFrameGenerator &&) noexcept;
  FsrFrameGenerator &operator=(FsrFrameGenerator &&) noexcept;

  /// For RendererOptions::frame_generator. Pictures of another size than the window do not count.
  FrameGenerator hook() noexcept;
  /// For SwapchainOptions::hooks, before all others.
  PresentHook present_hook() noexcept;

  void set_enabled(bool enabled) noexcept;
  /// Blend this over every picture, with its colors multiplied by alpha. Draw text and menus there and not into the
  /// picture, or movement behind them smears them. An empty one turns it off.
  void set_overlay(Texture texture) noexcept;
  /// The last frame showed a picture in between. Not so for frames without a Renderer::draw().
  bool active() const noexcept;
  /// Empty before the first picture.
  const std::string &version() const noexcept;

private:
  struct Impl;
  explicit FsrFrameGenerator(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
