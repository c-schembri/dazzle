#include "layer.hpp"
#include <cfloat>
#include <string>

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

struct WindowPlatform final : ImGuiPlatform {
  Window &window;
  std::string clipboard;

  explicit WindowPlatform(Window &window) : window(window)
  {
  }

  static WindowPlatform &current()
  {
    return *static_cast<WindowPlatform *>(ImGui::GetIO().BackendPlatformUserData);
  }

  void open() override
  {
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
  }

  ImVec2 size() const override
  {
    return {static_cast<f32>(window.width()), static_cast<f32>(window.height())};
  }

  f32 scale() const override
  {
    return window.scale();
  }

  void show(ImGuiMouseCursor cursor) override
  {
    window.set_cursor(cursor_of(cursor));
  }
};

} // namespace

Result<ImGuiLayer> ImGuiLayer::create(Device &device, Window &window, Format format)
{
  return Impl::make(device, format, std::make_unique<WindowPlatform>(window));
}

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

} // namespace dazzle
