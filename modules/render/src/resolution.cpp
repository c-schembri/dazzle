#include <dazzle/render/resolution.hpp>
#include <algorithm>
#include <cmath>

namespace dazzle {

ResolutionScaler::ResolutionScaler(f64 milliseconds, f32 minimum, f32 maximum) noexcept
    : budget_(milliseconds), minimum_(minimum), maximum_(maximum), scale_(maximum)
{
}

f32 ResolutionScaler::update(f64 milliseconds) noexcept
{
  if (milliseconds <= 0) {
    return scale_;
  }
  // Too slow counts at once, but one quick frame proves nothing.
  smooth_ = milliseconds > smooth_ ? milliseconds : smooth_ + (milliseconds - smooth_) * 0.1;
  auto load = smooth_ / budget_;
  if (load > 0.8 && load < 0.97) {
    return scale_;
  }
  // The time follows the number of pixels, more or less. Small steps make up for the rest.
  auto wanted = scale_ * std::sqrt(0.9 / load);
  auto next = std::clamp(wanted, scale_ * 0.85, scale_ * 1.02);
  auto last = scale_;
  scale_ = std::clamp(static_cast<f32>(next), minimum_, maximum_);
  // What was measured belongs to the old size.
  smooth_ *= static_cast<f64>(scale_) * scale_ / (static_cast<f64>(last) * last);
  return scale_;
}

} // namespace dazzle
