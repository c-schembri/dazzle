#pragma once

#include <dazzle/imgui.hpp>
#include <imgui.h>
#include <cstddef>

#if IMGUI_VERSION_NUM < 19240
#error "Dazzle needs Dear ImGui 1.92.4 or newer"
#endif
static_assert(
  sizeof(ImDrawVert) == 20 && offsetof(ImDrawVert, uv) == 8 && offsetof(ImDrawVert, col) == 16,
  "Dazzle needs the usual ImDrawVert");

namespace dazzle {

/// The window under ImGui. Its context is current in every call.
struct ImGuiPlatform {
  virtual ~ImGuiPlatform() = default;
  /// Set up what ImGui asks a platform for.
  virtual void open() = 0;

  /// Before each frame.
  virtual void update()
  {
  }

  virtual ImVec2 size() const = 0;
  virtual f32 scale() const = 0;
  virtual void show(ImGuiMouseCursor cursor) = 0;

  virtual bool add(u32, u64, i64)
  {
    return false;
  }
};

struct ImGuiLayer::Impl {
  Device &device;
  Format format;
  std::unique_ptr<ImGuiPlatform> platform;
  Pipeline pipeline;
  ImGuiContext *context = nullptr;
  ImGuiMouseCursor cursor = ImGuiMouseCursor_Arrow;
  f32 scale = 1;
  i64 last_frame = 0;

  Impl(Device &device, Format format, std::unique_ptr<ImGuiPlatform> platform)
      : device(device), format(format), platform(std::move(platform))
  {
  }

  ~Impl();

  static Result<ImGuiLayer> make(Device &device, Format format, std::unique_ptr<ImGuiPlatform> platform);
  Result<void> open();
  void forget(ImTextureData &texture);
  void update(Frame &frame, ImTextureData &texture);
};

} // namespace dazzle
