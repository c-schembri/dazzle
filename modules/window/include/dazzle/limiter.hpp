#pragma once

#include <dazzle/types.hpp>

namespace dazzle {

/// Holds a loop to a steady rate. Call wait() once in each round, before looking at input. One thread uses it.
class FrameLimiter {
public:
  /// Rounds per second. Zero or less never waits.
  explicit FrameLimiter(f64 rate);
  ~FrameLimiter();
  FrameLimiter(const FrameLimiter &) = delete;
  FrameLimiter &operator=(const FrameLimiter &) = delete;

  void set_rate(f64 rate) noexcept;
  /// Sleep until the next round is due, to within a small part of a millisecond. A round that took too long moves the
  /// later ones, so they do not hurry to catch up.
  void wait();

private:
  void *timer_ = nullptr;
  i64 period_ = 0;
  i64 next_ = 0;
};

} // namespace dazzle
