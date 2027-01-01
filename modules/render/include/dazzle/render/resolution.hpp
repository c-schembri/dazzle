#pragma once

#include <dazzle/types.hpp>

namespace dazzle {

/// Finds the Scene::render_scale that keeps the GPU within its time. One thread uses it.
class ResolutionScaler {
public:
  /// Time for one frame, and the smallest and largest scale to choose.
  explicit ResolutionScaler(f64 milliseconds, f32 minimum = 0.5f, f32 maximum = 1) noexcept;

  /// Tell it how long the newest finished frame took on the GPU, and get the scale for the next one. Small differences
  /// change nothing, so the picture does not flutter.
  f32 update(f64 milliseconds) noexcept;

  f32 scale() const noexcept
  {
    return scale_;
  }

private:
  f64 budget_;
  f32 minimum_;
  f32 maximum_;
  f32 scale_;
  f64 smooth_ = 0;
};

} // namespace dazzle
