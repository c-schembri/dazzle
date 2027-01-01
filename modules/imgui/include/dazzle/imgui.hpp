#pragma once

#include <dazzle/gpu/device.hpp>
#include <memory>

#ifdef DAZZLE_HAS_WINDOW
#include <dazzle/window.hpp>
#endif

namespace dazzle {

/// Dear ImGui for a window and a Device. Creates the ImGui context, so call any ImGui function between begin_frame()
/// and draw(). One thread uses it at a time. It must go before its Device, which must not move, and before its window.
class ImGuiLayer {
public:
#ifdef DAZZLE_HAS_WINDOW
  /// Takes the format of the textures that it will draw into. The Window must not move.
  static Result<ImGuiLayer> create(Device &device, Window &window, Format format);
#endif
  /// The same for any other window. Takes its HWND, and needs all of its messages through the second add().
  static Result<ImGuiLayer> create(Device &device, void *window, Format format);
  ~ImGuiLayer();
  ImGuiLayer(ImGuiLayer &&) noexcept;
  ImGuiLayer &operator=(ImGuiLayer &&) noexcept;

#ifdef DAZZLE_HAS_WINDOW
  /// Pass on an event of the Window.
  void add(const Event &event);
#endif
  /// Pass on a message of an HWND, as its window procedure got it. If this returns true, the procedure must return 1
  /// and do nothing else with the message: ImGui then chose the shape of the pointer. Belongs on the thread that uses
  /// ImGui. That may be another one than that of the window, if the messages arrive in order. ImGui can then neither
  /// shape the pointer nor follow drags out of the window.
  bool add(u32 message, u64 wparam, i64 lparam);
  /// The mouse is over ImGui, or the keyboard belongs to one of its fields. The game should then ignore that input.
  bool wants_mouse() const noexcept;
  bool wants_keyboard() const noexcept;

  void begin_frame();
  /// Draw everything since begin_frame() on top of a texture.
  void draw(Frame &frame, Texture target);

  /// Dear ImGui's name for a texture, for ImGui::Image().
  static u64 texture_id(const Device &device, Texture texture);

private:
  struct Impl;
  explicit ImGuiLayer(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
