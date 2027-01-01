#pragma once

#include <dazzle/types.hpp>
#include <bitset>
#include <optional>
#include <string>

namespace dazzle {

/// A key by its place on the keyboard, named after a US layout. W, A, S and D therefore stay together on every layout.
/// Use key_name() to show the letter that the user's own keyboard has there.
enum class Key : u16 {
  none = 0,
  escape = 0x01,
  digit_1 = 0x02,
  digit_2,
  digit_3,
  digit_4,
  digit_5,
  digit_6,
  digit_7,
  digit_8,
  digit_9,
  digit_0,
  minus,
  equals,
  backspace,
  tab,
  q,
  w,
  e,
  r,
  t,
  y,
  u,
  i,
  o,
  p,
  left_bracket,
  right_bracket,
  enter,
  left_control,
  a,
  s,
  d,
  f,
  g,
  h,
  j,
  k,
  l,
  semicolon,
  apostrophe,
  grave,
  left_shift,
  backslash,
  z,
  x,
  c,
  v,
  b,
  n,
  m,
  comma,
  period,
  slash,
  right_shift,
  keypad_multiply,
  left_alt,
  space,
  caps_lock,
  f1,
  f2,
  f3,
  f4,
  f5,
  f6,
  f7,
  f8,
  f9,
  f10,
  pause,
  scroll_lock,
  keypad_7,
  keypad_8,
  keypad_9,
  keypad_minus,
  keypad_4,
  keypad_5,
  keypad_6,
  keypad_plus,
  keypad_1,
  keypad_2,
  keypad_3,
  keypad_0,
  keypad_period,
  /// The extra key beside the left Shift on European keyboards.
  non_us_backslash = 0x56,
  f11 = 0x57,
  f12 = 0x58,
  keypad_enter = 0x11c,
  right_control = 0x11d,
  keypad_divide = 0x135,
  print_screen = 0x137,
  right_alt = 0x138,
  num_lock = 0x145,
  home = 0x147,
  up = 0x148,
  page_up = 0x149,
  left = 0x14b,
  right = 0x14d,
  end = 0x14f,
  down = 0x150,
  page_down = 0x151,
  insert = 0x152,
  del = 0x153,
  left_super = 0x15b,
  right_super = 0x15c,
  menu = 0x15d,
  count = 0x200,
};

/// What the user's keyboard layout calls a key, in UTF-8. Empty if Windows has no name for it.
std::string key_name(Key key);

enum class MouseButton : u8 {
  left,
  right,
  middle,
  back,
  forward,
  count,
};

/// Modifier keys held during an event.
struct Modifiers {
  bool shift = false;
  bool control = false;
  bool alt = false;
  bool super = false;
};

enum class EventType : u8 {
  /// The user wants to close the window. It stays open until the program destroys it.
  close,
  /// width and height hold the new size in pixels. Both are zero while minimized.
  resize,
  /// scale holds the new factor, such as 1.5 on a display set to 150%.
  scale,
  focus,
  /// Keys and buttons that were held have already been released by earlier events.
  blur,
  /// Nobody can see the window, or can see it again.
  minimize,
  restore,
  key_down,
  key_up,
  /// text holds what was typed, in UTF-8, after the keyboard layout and input method had their say.
  text,
  /// text holds unfinished input of an input method, to be shown at the cursor. Empty when it ends.
  composition,
  /// x and y hold the position in pixels inside the window.
  mouse_move,
  mouse_leave,
  mouse_down,
  mouse_up,
  /// x and y hold scroll steps, to the right and up.
  wheel,
  /// x and y hold raw movement while the mouse is captured, without pointer acceleration.
  mouse_delta,
  /// text holds the path of one file that was dropped on the window.
  drop,
};

/// Something that happened to a window. Only the fields that the type mentions are set.
struct Event {
  EventType type{};
  /// Moment on the clock of time_ns().
  i64 time = 0;
  Key key = Key::none;
  /// The key was already down.
  bool repeat = false;
  MouseButton button{};
  Modifiers modifiers;
  f32 x = 0;
  f32 y = 0;
  u32 width = 0;
  u32 height = 0;
  f32 scale = 1;
  std::string text;
};

/// Nanoseconds on a steady clock.
i64 time_ns() noexcept;

/// Which keys and buttons are down, and how far the mouse moved, according to the events it was given.
class InputState {
public:
  /// Forget movement and presses of the last frame. Call before adding the events of a new one.
  void begin_frame() noexcept;
  void add(const Event &event) noexcept;

  bool down(Key key) const noexcept;
  bool down(MouseButton button) const noexcept;
  /// It went down during this frame, even if it came up again.
  bool pressed(Key key) const noexcept;
  bool pressed(MouseButton button) const noexcept;

  /// Position inside the window, in pixels.
  f32 mouse_x = 0;
  f32 mouse_y = 0;
  /// Raw movement and scroll steps of this frame.
  f32 delta_x = 0;
  f32 delta_y = 0;
  f32 wheel_x = 0;
  f32 wheel_y = 0;

private:
  std::bitset<static_cast<std::size_t>(Key::count)> keys_;
  std::bitset<static_cast<std::size_t>(Key::count)> pressed_keys_;
  std::bitset<static_cast<std::size_t>(MouseButton::count)> buttons_;
  std::bitset<static_cast<std::size_t>(MouseButton::count)> pressed_buttons_;
};

/// One controller. Sticks run from -1 to 1 and triggers from 0 to 1, with the usual dead zones removed.
struct Gamepad {
  f32 left_x = 0;
  f32 left_y = 0;
  f32 right_x = 0;
  f32 right_y = 0;
  f32 left_trigger = 0;
  f32 right_trigger = 0;
  bool up = false;
  bool down = false;
  bool left = false;
  bool right = false;
  bool a = false;
  bool b = false;
  bool x = false;
  bool y = false;
  bool start = false;
  bool back = false;
  bool left_shoulder = false;
  bool right_shoulder = false;
  bool left_stick = false;
  bool right_stick = false;
};

/// Controllers that Dazzle can read at once.
inline constexpr u32 gamepad_limit = 8;

/// The current state of a controller, or nothing if none is connected at this index. The first four places are for
/// controllers that speak XInput, and the others for DualShock 4, DualSense and some 800 more that Dazzle has a mapping
/// for. Buttons go by their place and not by what is printed on them: a is the lowest of the four, so the cross of Sony
/// and the B of Nintendo. Those others need a Window with the focus, and show up with their first report. Empty places
/// are only looked at once a second, because asking is slow. Thread-safe.
std::optional<Gamepad> read_gamepad(u32 index) noexcept;

/// Teach Dazzle more controllers, one in each line, in the format of SDL and of the list at
/// https://github.com/mdqinc/SDL_GameControllerDB. They go before those that Dazzle brings. Lines for other systems are
/// skipped. Returns how many were taken. Thread-safe.
u32 add_gamepad_mappings(std::string_view lines);

/// Set the motors of a controller, from 0 to 1. They keep running until they are set to 0. Only works with XInput.
/// Thread-safe.
void rumble(u32 index, f32 low, f32 high) noexcept;

} // namespace dazzle
