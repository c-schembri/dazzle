#include "layer.hpp"
#include <ImGuiPS.h>
#include <ImGuiVS.h>
#include <algorithm>
#include <chrono>

namespace dazzle {

ImGuiLayer::Impl::~Impl()
{
  if (!context) {
    return;
  }
  ImGui::SetCurrentContext(context);
  for (auto *texture : ImGui::GetPlatformIO().Textures) {
    if (texture->RefCount == 1) {
      forget(*texture);
    }
  }
  // ImGui checks that nothing of a backend is left.
  auto &io = ImGui::GetIO();
  io.BackendRendererUserData = nullptr;
  io.BackendPlatformUserData = nullptr;
  io.BackendRendererName = nullptr;
  io.BackendPlatformName = nullptr;
  io.BackendFlags = ImGuiBackendFlags_None;
  ImGui::GetPlatformIO().ClearPlatformHandlers();
  auto &viewport = *ImGui::GetMainViewport();
  viewport.PlatformHandle = viewport.PlatformHandleRaw = nullptr;
  ImGui::DestroyContext(context);
  device.destroy(pipeline);
}

Result<ImGuiLayer> ImGuiLayer::Impl::make(Device &device, Format format, std::unique_ptr<ImGuiPlatform> platform)
{
  auto impl = std::make_unique<Impl>(device, format, std::move(platform));
  if (auto opened = impl->open(); !opened) {
    return fail(opened.error());
  }
  return ImGuiLayer(std::move(impl));
}

Result<void> ImGuiLayer::Impl::open()
{
  context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  auto &io = ImGui::GetIO();
  // A library has no business leaving files behind.
  io.IniFilename = nullptr;
  io.BackendPlatformName = "dazzle";
  io.BackendRendererName = "dazzle";
  io.BackendRendererUserData = this;
  io.BackendPlatformUserData = platform.get();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures |
    ImGuiBackendFlags_HasMouseCursors;
  platform->open();

  auto made = device.create_pipeline(
    GraphicsPipelineDesc{
      .vertex = Shader(ImGuiVS),
      .pixel = Shader(ImGuiPS),
      .colors = {{format, Blend::alpha}},
      .cull = Cull::none,
      .name = "ImGui",
    });
  if (!made) {
    return fail(made.error());
  }
  pipeline = *made;
  return {};
}

void ImGuiLayer::Impl::forget(ImTextureData &texture)
{
  if (auto *handle = static_cast<Texture *>(texture.BackendUserData)) {
    device.destroy(*handle);
    delete handle;
  }
  texture.SetTexID(ImTextureID_Invalid);
  texture.BackendUserData = nullptr;
  texture.SetStatus(ImTextureStatus_Destroyed);
}

void ImGuiLayer::Impl::update(Frame &frame, ImTextureData &texture)
{
  if (texture.Status == ImTextureStatus_WantDestroy) {
    if (texture.UnusedFrames > 0) {
      forget(texture);
    }
    return;
  }
  if (texture.Status == ImTextureStatus_OK || texture.Status == ImTextureStatus_Destroyed) {
    return;
  }
  auto bytes = std::as_bytes(
    std::span(static_cast<const u8 *>(texture.GetPixels()), static_cast<std::size_t>(texture.GetSizeInBytes())));
  if (texture.Status == ImTextureStatus_WantCreate) {
    auto made = device.create_texture({
      .width = static_cast<u32>(texture.Width),
      .height = static_cast<u32>(texture.Height),
      .name = "ImGui",
    });
    if (!made || !device.upload(*made, bytes)) {
      // ImGui asks again in the next frame.
      return;
    }
    texture.BackendUserData = new Texture(*made);
    texture.SetTexID(texture_id(device, *made));
  } else {
    auto handle = *static_cast<Texture *>(texture.BackendUserData);
    auto &area = texture.UpdateRect;
    auto pitch = static_cast<u32>(texture.GetPitch());
    auto start = static_cast<std::size_t>(area.y) * pitch + static_cast<std::size_t>(area.x) * texture.BytesPerPixel;
    TextureRegion region{.x = area.x, .y = area.y, .width = area.w, .height = area.h};
    auto pass = frame.copy({.name = "ImGui textures", .uses = {{handle, Access::copy_destination}}});
    pass.write(handle, region, bytes.subspan(start), pitch);
  }
  texture.SetStatus(ImTextureStatus_OK);
}

ImGuiLayer::ImGuiLayer(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

ImGuiLayer::~ImGuiLayer() = default;
ImGuiLayer::ImGuiLayer(ImGuiLayer &&) noexcept = default;
ImGuiLayer &ImGuiLayer::operator=(ImGuiLayer &&) noexcept = default;

bool ImGuiLayer::add(u32 message, u64 wparam, i64 lparam)
{
  ImGui::SetCurrentContext(impl_->context);
  return impl_->platform->add(message, wparam, lparam);
}

bool ImGuiLayer::wants_mouse() const noexcept
{
  ImGui::SetCurrentContext(impl_->context);
  return ImGui::GetIO().WantCaptureMouse;
}

bool ImGuiLayer::wants_keyboard() const noexcept
{
  ImGui::SetCurrentContext(impl_->context);
  return ImGui::GetIO().WantCaptureKeyboard;
}

void ImGuiLayer::begin_frame()
{
  ImGui::SetCurrentContext(impl_->context);
  auto &io = ImGui::GetIO();
  auto &platform = *impl_->platform;
  platform.update();
  io.DisplaySize = platform.size();
  auto now = std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(1);
  io.DeltaTime = impl_->last_frame ? std::max(1e-6f, static_cast<f32>(now - impl_->last_frame) / 1e9f) : 1 / 60.0f;
  impl_->last_frame = now;
  if (auto scale = platform.scale(); scale != impl_->scale) {
    ImGui::GetStyle().ScaleAllSizes(scale / impl_->scale);
    ImGui::GetStyle().FontScaleDpi = scale;
    impl_->scale = scale;
  }
  ImGui::NewFrame();
}

void ImGuiLayer::draw(Frame &frame, Texture target)
{
  ImGui::SetCurrentContext(impl_->context);
  ImGui::Render();
  if (auto cursor = ImGui::GetMouseCursor(); cursor != impl_->cursor) {
    impl_->cursor = cursor;
    impl_->platform->show(cursor);
  }
  auto &data = *ImGui::GetDrawData();
  if (data.Textures) {
    for (auto *texture : *data.Textures) {
      impl_->update(frame, *texture);
    }
  }
  if (!data.Valid || data.DisplaySize.x <= 0 || data.DisplaySize.y <= 0 || !data.TotalIdxCount) {
    return;
  }

  struct Constants {
    f32 scale[2];
    f32 offset[2];
    u32 vertices;
    u32 first;
    u32 image;
    u32 linear_target;
  } constants{
    .scale = {2 / data.DisplaySize.x, -2 / data.DisplaySize.y},
    .offset = {-1 - data.DisplayPos.x * 2 / data.DisplaySize.x, 1 + data.DisplayPos.y * 2 / data.DisplaySize.y},
    .linear_target = format_info(impl_->format).srgb || impl_->format == Format::rgba16_float,
  };

  auto pass = frame.render({.name = "ImGui", .colors = {{.texture = target, .load = Load::load}}});
  if (!pass.bind(impl_->pipeline)) {
    return;
  }
  for (auto *list : data.CmdLists) {
    auto count = static_cast<std::size_t>(list->IdxBuffer.Size);
    if (!count) {
      continue;
    }
    constants.vertices = frame.structured(
      std::span<const ImDrawVert>(list->VtxBuffer.Data, static_cast<std::size_t>(list->VtxBuffer.Size)));
    auto indices = frame.allocate(count * sizeof(ImDrawIdx));
    std::memcpy(indices.bytes.data(), list->IdxBuffer.Data, count * sizeof(ImDrawIdx));
    pass.indices(indices, sizeof(ImDrawIdx));
    for (auto &command : list->CmdBuffer) {
      if (command.UserCallback) {
        // There is no state to reset, and nothing else makes sense without knowing the pass.
        continue;
      }
      auto left = std::max(0.0f, command.ClipRect.x - data.DisplayPos.x);
      auto top = std::max(0.0f, command.ClipRect.y - data.DisplayPos.y);
      auto right = std::min(data.DisplaySize.x, command.ClipRect.z - data.DisplayPos.x);
      auto bottom = std::min(data.DisplaySize.y, command.ClipRect.w - data.DisplayPos.y);
      if (right <= left || bottom <= top) {
        continue;
      }
      pass.scissor(
        static_cast<i32>(left),
        static_cast<i32>(top),
        static_cast<u32>(right - left),
        static_cast<u32>(bottom - top));
      constants.first = command.VtxOffset;
      // The first index stands for no texture in ImGui, so names start at 1.
      constants.image = static_cast<u32>(command.GetTexID() - 1);
      pass.constants(constants);
      pass.draw_indexed(command.ElemCount, 1, command.IdxOffset);
    }
  }
}

u64 ImGuiLayer::texture_id(const Device &device, Texture texture)
{
  return static_cast<u64>(device.sampled(texture)) + 1;
}

} // namespace dazzle
