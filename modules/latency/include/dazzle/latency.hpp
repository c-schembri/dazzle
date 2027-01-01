#pragma once

#include <dazzle/gpu/swapchain.hpp>

namespace dazzle {

enum class LatencyMethod : u8 {
  /// Neither the card nor its driver offers anything.
  none,
  /// AMD Radeon Anti-Lag 2.
  anti_lag,
  /// NVIDIA Reflex.
  reflex,
};

struct LatencyOptions {
  bool enabled = true;
  /// Keep the clock of the card high, which takes more power. Only for Reflex.
  bool boost = false;
  /// Draw no more pictures than this in a second. Zero means no limit. Does nothing with LatencyMethod::none, and
  /// Anti-Lag 2 keeps to it only while the window is in front.
  u32 maximum_fps = 0;
};

/// Shortens the time between input and picture with what the maker of the card offers. The driver then lets each frame
/// start just early enough, so that none waits in a queue.
///
/// Use it on the thread that draws. It must outlive the Swapchain that uses its hook(), and go before the Device.
class LatencyReducer {
public:
  /// Works on every card, and does nothing where there is no method.
  explicit LatencyReducer(Device &device, const LatencyOptions &options = {});
  ~LatencyReducer();
  LatencyReducer(LatencyReducer &&) noexcept;
  LatencyReducer &operator=(LatencyReducer &&) noexcept;

  LatencyMethod method() const noexcept;
  void configure(const LatencyOptions &options);

  /// For SwapchainOptions::hooks, after that of a library that makes pictures in between.
  PresentHook hook() noexcept;

  /// Sleep for as long as the driver wants to. Call it once for each frame, after Swapchain::wait() and right before
  /// reading input.
  void wait();
  /// Input is read and the world has moved, so drawing begins. Optional: Reflex then tells in its statistics how long
  /// each part takes.
  void simulated();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
