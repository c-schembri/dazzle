#include "playstation.hpp"
#include "text.hpp"
#include <dazzle/input.hpp>
#include <windows.h>
#include <xinput.h>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace dazzle {

namespace {

constexpr i64 second = 1'000'000'000;

// When each empty place may be looked at again.
std::atomic<i64> retry[detail::xinput_limit];

struct Stick {
  f32 x;
  f32 y;
};

Stick stick(SHORT x, SHORT y, f32 dead_zone)
{
  auto length = std::sqrt(static_cast<f32>(x) * x + static_cast<f32>(y) * y);
  if (length <= dead_zone) {
    return {};
  }
  auto strength = std::min(1.0f, (length - dead_zone) / (32767 - dead_zone));
  return {x / length * strength, y / length * strength};
}

f32 trigger(BYTE value)
{
  constexpr f32 dead_zone = XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
  return std::max(0.0f, (value - dead_zone) / (255 - dead_zone));
}

} // namespace

namespace detail {

std::wstring widen(std::string_view text)
{
  auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(size, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

std::string narrow(std::wstring_view text)
{
  auto length = static_cast<int>(text.size());
  auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
  std::string out(size, '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), size, nullptr, nullptr);
  return out;
}

} // namespace detail

i64 time_ns() noexcept
{
  static const i64 frequency = [] {
    LARGE_INTEGER value;
    QueryPerformanceFrequency(&value);
    return value.QuadPart;
  }();
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  // Split up, because the product of both would overflow after a few hours.
  return now.QuadPart / frequency * second + now.QuadPart % frequency * second / frequency;
}

std::string key_name(Key key)
{
  wchar_t name[64];
  auto size = GetKeyNameTextW(static_cast<LONG>(key) << 16, name, static_cast<int>(std::size(name)));
  return detail::narrow({name, static_cast<std::size_t>(std::max(0, size))});
}

void InputState::begin_frame() noexcept
{
  delta_x = 0;
  delta_y = 0;
  wheel_x = 0;
  wheel_y = 0;
  pressed_keys_.reset();
  pressed_buttons_.reset();
}

void InputState::add(const Event &event) noexcept
{
  auto key = static_cast<std::size_t>(event.key) % keys_.size();
  auto button = static_cast<std::size_t>(event.button) % buttons_.size();
  switch (event.type) {
  case EventType::key_down:
    if (!event.repeat) {
      pressed_keys_.set(key);
    }
    keys_.set(key);
    break;
  case EventType::key_up:
    keys_.reset(key);
    break;
  case EventType::mouse_down:
    pressed_buttons_.set(button);
    buttons_.set(button);
    break;
  case EventType::mouse_up:
    buttons_.reset(button);
    break;
  case EventType::mouse_move:
    mouse_x = event.x;
    mouse_y = event.y;
    break;
  case EventType::mouse_delta:
    delta_x += event.x;
    delta_y += event.y;
    break;
  case EventType::wheel:
    wheel_x += event.x;
    wheel_y += event.y;
    break;
  default:
    break;
  }
}

bool InputState::down(Key key) const noexcept
{
  return keys_[static_cast<std::size_t>(key) % keys_.size()];
}

bool InputState::down(MouseButton button) const noexcept
{
  return buttons_[static_cast<std::size_t>(button) % buttons_.size()];
}

bool InputState::pressed(Key key) const noexcept
{
  return pressed_keys_[static_cast<std::size_t>(key) % keys_.size()];
}

bool InputState::pressed(MouseButton button) const noexcept
{
  return pressed_buttons_[static_cast<std::size_t>(button) % buttons_.size()];
}

std::optional<Gamepad> read_gamepad(u32 index) noexcept
{
  if (index >= gamepad_limit) {
    return std::nullopt;
  }
  if (index >= detail::xinput_limit) {
    return detail::read_playstation(index - detail::xinput_limit);
  }
  if (time_ns() < retry[index].load(std::memory_order_relaxed)) {
    return std::nullopt;
  }
  XINPUT_STATE state{};
  if (XInputGetState(index, &state) != ERROR_SUCCESS) {
    retry[index].store(time_ns() + second, std::memory_order_relaxed);
    return std::nullopt;
  }
  auto &pad = state.Gamepad;
  auto held = [&](WORD button) {
    return (pad.wButtons & button) != 0;
  };
  auto left = stick(pad.sThumbLX, pad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
  auto right = stick(pad.sThumbRX, pad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
  return Gamepad{
    .left_x = left.x,
    .left_y = left.y,
    .right_x = right.x,
    .right_y = right.y,
    .left_trigger = trigger(pad.bLeftTrigger),
    .right_trigger = trigger(pad.bRightTrigger),
    .up = held(XINPUT_GAMEPAD_DPAD_UP),
    .down = held(XINPUT_GAMEPAD_DPAD_DOWN),
    .left = held(XINPUT_GAMEPAD_DPAD_LEFT),
    .right = held(XINPUT_GAMEPAD_DPAD_RIGHT),
    .a = held(XINPUT_GAMEPAD_A),
    .b = held(XINPUT_GAMEPAD_B),
    .x = held(XINPUT_GAMEPAD_X),
    .y = held(XINPUT_GAMEPAD_Y),
    .start = held(XINPUT_GAMEPAD_START),
    .back = held(XINPUT_GAMEPAD_BACK),
    .left_shoulder = held(XINPUT_GAMEPAD_LEFT_SHOULDER),
    .right_shoulder = held(XINPUT_GAMEPAD_RIGHT_SHOULDER),
    .left_stick = held(XINPUT_GAMEPAD_LEFT_THUMB),
    .right_stick = held(XINPUT_GAMEPAD_RIGHT_THUMB),
  };
}

void rumble(u32 index, f32 low, f32 high) noexcept
{
  if (index >= detail::xinput_limit) {
    return;
  }
  auto speed = [](f32 value) {
    return static_cast<WORD>(std::clamp(value, 0.0f, 1.0f) * 65535);
  };
  XINPUT_VIBRATION motors{speed(low), speed(high)};
  XInputSetState(index, &motors);
}

} // namespace dazzle
