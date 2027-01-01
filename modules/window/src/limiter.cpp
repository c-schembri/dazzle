#include <dazzle/input.hpp>
#include <dazzle/limiter.hpp>
#include <windows.h>

namespace dazzle {

namespace {

// Timers ring up to this much late, so the rest is spent looking at the clock.
constexpr i64 timer_slack = 600'000;

} // namespace

FrameLimiter::FrameLimiter(f64 rate)
    : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))
{
  set_rate(rate);
}

FrameLimiter::~FrameLimiter()
{
  if (timer_) {
    CloseHandle(timer_);
  }
}

void FrameLimiter::set_rate(f64 rate) noexcept
{
  period_ = rate > 0 ? static_cast<i64>(1e9 / rate) : 0;
}

void FrameLimiter::wait()
{
  if (!period_) {
    return;
  }
  auto now = time_ns();
  if (now >= next_) {
    // The first round, or one that is late.
    next_ = now - next_ < period_ ? next_ + period_ : now + period_;
    return;
  }
  auto sleep = next_ - now - timer_slack;
  if (sleep > 0 && timer_) {
    LARGE_INTEGER due{};
    // Negative times count from now, in steps of 100 nanoseconds.
    due.QuadPart = -(sleep / 100);
    if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer_, INFINITE);
    }
  }
  while (time_ns() < next_) {
    YieldProcessor();
  }
  next_ += period_;
}

} // namespace dazzle
