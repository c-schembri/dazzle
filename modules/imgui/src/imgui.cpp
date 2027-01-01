#include <ImGuiPS.h>
#include <ImGuiVS.h>
#include <dazzle/imgui.hpp>
#include <imgui.h>
#include <algorithm>
#include <cfloat>

namespace dazzle {

namespace {

ImGuiKey key_of(Key key)
{
  // Letters go by what is printed on the key, so that Ctrl+Z is where the user expects it.
  auto name = key_name(key);
  if (name.size() == 1 && name[0] >= 'A' && name[0] <= 'Z') {
    return static_cast<ImGuiKey>(ImGuiKey_A + (name[0] - 'A'));
  }
  auto value = static_cast<i32>(key);
  auto between = [&](Key first, Key last, ImGuiKey start) {
    bool inside = key >= first && key <= last;
    return inside ? static_cast<ImGuiKey>(start + value - static_cast<i32>(first)) : ImGuiKey_None;
  };
  if (auto digit = between(Key::digit_1, Key::digit_9, ImGuiKey_1)) {
    return digit;
  }
  if (auto function = between(Key::f1, Key::f10, ImGuiKey_F1)) {
    return function;
  }
  switch (key) {
  case Key::digit_0:
    return ImGuiKey_0;
  case Key::f11:
    return ImGuiKey_F11;
  case Key::f12:
    return ImGuiKey_F12;
  case Key::escape:
    return ImGuiKey_Escape;
  case Key::tab:
    return ImGuiKey_Tab;
  case Key::enter:
    return ImGuiKey_Enter;
  case Key::keypad_enter:
    return ImGuiKey_KeypadEnter;
  case Key::backspace:
    return ImGuiKey_Backspace;
  case Key::space:
    return ImGuiKey_Space;
  case Key::insert:
    return ImGuiKey_Insert;
  case Key::del:
    return ImGuiKey_Delete;
  case Key::home:
    return ImGuiKey_Home;
  case Key::end:
    return ImGuiKey_End;
  case Key::page_up:
    return ImGuiKey_PageUp;
  case Key::page_down:
    return ImGuiKey_PageDown;
  case Key::left:
    return ImGuiKey_LeftArrow;
  case Key::right:
    return ImGuiKey_RightArrow;
  case Key::up:
    return ImGuiKey_UpArrow;
  case Key::down:
    return ImGuiKey_DownArrow;
  case Key::left_shift:
    return ImGuiKey_LeftShift;
  case Key::right_shift:
    return ImGuiKey_RightShift;
  case Key::left_control:
    return ImGuiKey_LeftCtrl;
  case Key::right_control:
    return ImGuiKey_RightCtrl;
  case Key::left_alt:
    return ImGuiKey_LeftAlt;
  case Key::right_alt:
    return ImGuiKey_RightAlt;
  default:
    return ImGuiKey_None;
  }
}

Cursor cursor_of(ImGuiMouseCursor cursor)
{
  switch (cursor) {
  case ImGuiMouseCursor_None:
    return Cursor::none;
  case ImGuiMouseCursor_TextInput:
    return Cursor::text;
  case ImGuiMouseCursor_ResizeAll:
    return Cursor::move;
  case ImGuiMouseCursor_ResizeNS:
    return Cursor::resize_vertical;
  case ImGuiMouseCursor_ResizeEW:
    return Cursor::resize_horizontal;
  case ImGuiMouseCursor_Hand:
    return Cursor::hand;
  default:
    return Cursor::arrow;
  }
}

} // namespace

struct ImGuiLayer::Impl {
  Device &device;
  Window &window;
  Format format;
  Pipeline pipeline;
  ImGuiContext *context = nullptr;
  std::string clipboard;
  ImGuiMouseCursor cursor = ImGuiMouseCursor_Arrow;
  f32 scale = 1;
  i64 last_frame = 0;

  Impl(Device &device, Window &window, Format format) : device(device), window(window), format(format)
  {
  }

  ~Impl()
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
    io.BackendRendererName = nullptr;
    io.BackendPlatformName = nullptr;
    io.BackendFlags = ImGuiBackendFlags_None;
    ImGui::GetPlatformIO().ClearPlatformHandlers();
    ImGui::DestroyContext(context);
    device.destroy(pipeline);
  }

  static Impl &current()
  {
    return *static_cast<Impl *>(ImGui::GetIO().BackendRendererUserData);
  }

  Result<void> open();
  void forget(ImTextureData &texture);
  void update(Frame &frame, ImTextureData &texture);
};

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
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures |
    ImGuiBackendFlags_HasMouseCursors;
  auto &platform = ImGui::GetPlatformIO();
  platform.Platform_GetClipboardTextFn = [](ImGuiContext *) -> const char * {
    auto &self = current();
    self.clipboard = self.window.clipboard();
    return self.clipboard.c_str();
  };
  platform.Platform_SetClipboardTextFn = [](ImGuiContext *, const char *text) {
    (void)current().window.set_clipboard(text);
  };
  platform.Platform_SetImeDataFn = [](ImGuiContext *, ImGuiViewport *, ImGuiPlatformImeData *data) {
    auto &window = current().window;
    if (data->WantVisible) {
      window.begin_text_input(
        static_cast<i32>(data->InputPos.x),
        static_cast<i32>(data->InputPos.y),
        static_cast<i32>(data->InputLineHeight));
    } else {
      window.end_text_input();
    }
  };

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

Result<ImGuiLayer> ImGuiLayer::create(Device &device, Window &window, Format format)
{
  auto impl = std::make_unique<Impl>(device, window, format);
  if (auto opened = impl->open(); !opened) {
    return fail(opened.error());
  }
  return ImGuiLayer(std::move(impl));
}

ImGuiLayer::ImGuiLayer(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

ImGuiLayer::~ImGuiLayer() = default;
ImGuiLayer::ImGuiLayer(ImGuiLayer &&) noexcept = default;
ImGuiLayer &ImGuiLayer::operator=(ImGuiLayer &&) noexcept = default;

void ImGuiLayer::add(const Event &event)
{
  ImGui::SetCurrentContext(impl_->context);
  auto &io = ImGui::GetIO();
  auto hold = [&] {
    io.AddKeyEvent(ImGuiMod_Ctrl, event.modifiers.control);
    io.AddKeyEvent(ImGuiMod_Shift, event.modifiers.shift);
    io.AddKeyEvent(ImGuiMod_Alt, event.modifiers.alt);
    io.AddKeyEvent(ImGuiMod_Super, event.modifiers.super);
  };
  switch (event.type) {
  case EventType::key_down:
  case EventType::key_up:
    hold();
    if (auto key = key_of(event.key)) {
      io.AddKeyEvent(key, event.type == EventType::key_down);
    }
    break;
  case EventType::text:
    io.AddInputCharactersUTF8(event.text.c_str());
    break;
  case EventType::mouse_move:
    io.AddMousePosEvent(event.x, event.y);
    break;
  case EventType::mouse_leave:
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    break;
  case EventType::mouse_down:
  case EventType::mouse_up: {
    constexpr i32 buttons[] = {0, 1, 2, 3, 4};
    io.AddMouseButtonEvent(buttons[static_cast<u32>(event.button)], event.type == EventType::mouse_down);
    break;
  }
  case EventType::wheel:
    io.AddMouseWheelEvent(-event.x, event.y);
    break;
  case EventType::focus:
  case EventType::blur:
    io.AddFocusEvent(event.type == EventType::focus);
    break;
  default:
    break;
  }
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
  auto &window = impl_->window;
  io.DisplaySize = {static_cast<f32>(window.width()), static_cast<f32>(window.height())};
  auto now = time_ns();
  io.DeltaTime = impl_->last_frame ? std::max(1e-6f, static_cast<f32>(now - impl_->last_frame) / 1e9f) : 1 / 60.0f;
  impl_->last_frame = now;
  if (auto scale = window.scale(); scale != impl_->scale) {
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
    impl_->window.set_cursor(cursor_of(cursor));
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
