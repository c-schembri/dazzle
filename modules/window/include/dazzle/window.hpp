#pragma once

#include <dazzle/input.hpp>
#include <dazzle/result.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dazzle {

enum class WindowMode : u8 {
  windowed,
  /// Covers the display without changing its resolution. Windows gives it the same low latency as exclusive
  /// fullscreen.
  borderless,
};

enum class Cursor : u8 {
  arrow,
  hand,
  text,
  crosshair,
  move,
  resize_horizontal,
  resize_vertical,
  wait,
  /// Invisible inside the window.
  none,
};

/// A display. Positions are pixels on the whole desktop.
struct Monitor {
  std::string name;
  i32 x = 0;
  i32 y = 0;
  u32 width = 0;
  u32 height = 0;
  f32 scale = 1;
  f32 refresh_rate = 60;
  bool primary = false;
};

/// The connected displays, the primary one first.
std::vector<Monitor> monitors();

struct WindowOptions {
  std::string title = "Dazzle";
  /// Size of the inside at a scale of 1. It grows with the scale of the display.
  u32 width = 1280;
  u32 height = 720;
  u32 minimum_width = 320;
  u32 minimum_height = 200;
  bool resizable = true;
  bool visible = true;
  /// Report files that are dropped on the window.
  bool accept_drops = false;
  WindowMode mode = WindowMode::windowed;
};

/// A window with a thread of its own, so dragging, resizing and slow frames never hold up input. Every method may be
/// called from any thread, several at once. Destroying the window closes it and ends its thread.
class Window {
public:
  static Result<Window> create(const WindowOptions &options = {});
  ~Window();
  Window(Window &&) noexcept;
  Window &operator=(Window &&) noexcept;

  /// Take everything that happened since the last call, in order. Nothing is dropped except mouse positions that were
  /// followed at once by another.
  std::vector<Event> take_events();
  /// Sleep until something happens or the time is up. Returns whether events are waiting.
  bool wait_events(u32 milliseconds) const;

  /// Inside size in pixels, or zero while minimized.
  u32 width() const noexcept;
  u32 height() const noexcept;
  f32 scale() const noexcept;
  bool focused() const noexcept;
  bool minimized() const noexcept;

  void set_title(std::string_view title);
  void set_visible(bool visible);
  /// Inside size at a scale of 1.
  void set_size(u32 width, u32 height);
  /// Borderless windows cover the display at an index of monitors(), or the nearest one. Returning to a window restores
  /// its old place.
  void set_mode(WindowMode mode, u32 monitor = ~0u);
  WindowMode mode() const noexcept;
  void set_cursor(Cursor cursor);
  /// Hide the pointer, hold it in place and report mouse_delta events instead of positions, as for a camera. Ends by
  /// itself when the window loses focus and returns with it.
  void capture_mouse(bool capture);
  /// Accept text from input methods, with their window near this place in pixels. Without this they stay closed, so
  /// that they cannot swallow game keys.
  void begin_text_input(i32 x, i32 y, i32 height);
  void end_text_input();

  /// Text on the clipboard in UTF-8, or an empty string.
  std::string clipboard() const;
  Result<void> set_clipboard(std::string_view text);

  /// The HWND, for libraries that need it.
  void *native_handle() const noexcept;

private:
  struct Impl;
  explicit Window(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
