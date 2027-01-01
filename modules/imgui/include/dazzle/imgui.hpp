#pragma once

#include <dazzle/gpu/device.hpp>
#include <dazzle/window.hpp>
#include <memory>

namespace dazzle {

/// Dear ImGui for a Window and a Device. Creates the ImGui context, so call any ImGui function between begin_frame()
/// and draw(). One thread uses it at a time. It must go before its Device and its Window, which must not move.
class ImGuiLayer {
public:
  /// Takes the format of the textures that it will draw into.
  static Result<ImGuiLayer> create(Device &device, Window &window, Format format);
  ~ImGuiLayer();
  ImGuiLayer(ImGuiLayer &&) noexcept;
  ImGuiLayer &operator=(ImGuiLayer &&) noexcept;

  /// Pass on an event of the window.
  void add(const Event &event);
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
