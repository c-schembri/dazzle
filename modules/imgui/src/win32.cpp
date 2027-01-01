#include "layer.hpp"
#include <Windows.h>
#include <windowsx.h>
#include <cfloat>
#include <utility>

namespace dazzle {

namespace {

// The bit of a key message that tells the keys on the right side and around the arrows from their twins.
constexpr u32 extended = KF_EXTENDED;

ImGuiKey key_of(u32 key, u32 details)
{
  auto between = [&](u32 first, u32 last, ImGuiKey start) {
    bool inside = key >= first && key <= last;
    return inside ? static_cast<ImGuiKey>(start + static_cast<i32>(key - first)) : ImGuiKey_None;
  };
  // Letters go by what is printed on the key, so that Ctrl+Z is where the user expects it.
  if (auto letter = between('A', 'Z', ImGuiKey_A)) {
    return letter;
  }
  if (auto digit = between('0', '9', ImGuiKey_0)) {
    return digit;
  }
  if (auto digit = between(VK_NUMPAD0, VK_NUMPAD9, ImGuiKey_Keypad0)) {
    return digit;
  }
  if (auto function = between(VK_F1, VK_F24, ImGuiKey_F1)) {
    return function;
  }
  bool right = details & extended;
  switch (key) {
  case VK_RETURN:
    return right ? ImGuiKey_KeypadEnter : ImGuiKey_Enter;
  case VK_SHIFT:
    return LOBYTE(details) == 0x36 ? ImGuiKey_RightShift : ImGuiKey_LeftShift;
  case VK_CONTROL:
    return right ? ImGuiKey_RightCtrl : ImGuiKey_LeftCtrl;
  case VK_MENU:
    return right ? ImGuiKey_RightAlt : ImGuiKey_LeftAlt;
  case VK_LWIN:
    return ImGuiKey_LeftSuper;
  case VK_RWIN:
    return ImGuiKey_RightSuper;
  case VK_APPS:
    return ImGuiKey_Menu;
  case VK_ESCAPE:
    return ImGuiKey_Escape;
  case VK_TAB:
    return ImGuiKey_Tab;
  case VK_BACK:
    return ImGuiKey_Backspace;
  case VK_SPACE:
    return ImGuiKey_Space;
  case VK_INSERT:
    return ImGuiKey_Insert;
  case VK_DELETE:
    return ImGuiKey_Delete;
  case VK_HOME:
    return ImGuiKey_Home;
  case VK_END:
    return ImGuiKey_End;
  case VK_PRIOR:
    return ImGuiKey_PageUp;
  case VK_NEXT:
    return ImGuiKey_PageDown;
  case VK_LEFT:
    return ImGuiKey_LeftArrow;
  case VK_RIGHT:
    return ImGuiKey_RightArrow;
  case VK_UP:
    return ImGuiKey_UpArrow;
  case VK_DOWN:
    return ImGuiKey_DownArrow;
  case VK_CAPITAL:
    return ImGuiKey_CapsLock;
  case VK_SCROLL:
    return ImGuiKey_ScrollLock;
  case VK_NUMLOCK:
    return ImGuiKey_NumLock;
  case VK_SNAPSHOT:
    return ImGuiKey_PrintScreen;
  case VK_PAUSE:
    return ImGuiKey_Pause;
  case VK_DECIMAL:
    return ImGuiKey_KeypadDecimal;
  case VK_DIVIDE:
    return ImGuiKey_KeypadDivide;
  case VK_MULTIPLY:
    return ImGuiKey_KeypadMultiply;
  case VK_SUBTRACT:
    return ImGuiKey_KeypadSubtract;
  case VK_ADD:
    return ImGuiKey_KeypadAdd;
  default:
    break;
  }
  // The codes of the other keys differ between layouts, but not their places.
  switch (LOBYTE(details)) {
  case 0x0c:
    return ImGuiKey_Minus;
  case 0x0d:
    return ImGuiKey_Equal;
  case 0x1a:
    return ImGuiKey_LeftBracket;
  case 0x1b:
    return ImGuiKey_RightBracket;
  case 0x27:
    return ImGuiKey_Semicolon;
  case 0x28:
    return ImGuiKey_Apostrophe;
  case 0x29:
    return ImGuiKey_GraveAccent;
  case 0x2b:
    return ImGuiKey_Backslash;
  case 0x33:
    return ImGuiKey_Comma;
  case 0x34:
    return ImGuiKey_Period;
  case 0x35:
    return ImGuiKey_Slash;
  case 0x56:
    return ImGuiKey_Oem102;
  default:
    return ImGuiKey_None;
  }
}

LPCWSTR shape_of(ImGuiMouseCursor cursor)
{
  switch (cursor) {
  case ImGuiMouseCursor_TextInput:
    return IDC_IBEAM;
  case ImGuiMouseCursor_ResizeAll:
    return IDC_SIZEALL;
  case ImGuiMouseCursor_ResizeNS:
    return IDC_SIZENS;
  case ImGuiMouseCursor_ResizeEW:
    return IDC_SIZEWE;
  case ImGuiMouseCursor_ResizeNESW:
    return IDC_SIZENESW;
  case ImGuiMouseCursor_ResizeNWSE:
    return IDC_SIZENWSE;
  case ImGuiMouseCursor_Hand:
    return IDC_HAND;
  case ImGuiMouseCursor_NotAllowed:
    return IDC_NO;
  default:
    return IDC_ARROW;
  }
}

struct Win32Platform final : ImGuiPlatform {
  HWND window;
  ImGuiMouseCursor cursor = ImGuiMouseCursor_Arrow;
  /// Mouse buttons that are down, one bit each.
  u32 buttons = 0;
  /// ImGui took the mouse for as long as a button is down, and not the program.
  bool captured = false;
  /// Keys such as Shift that are down, in the order of ImGui.
  u32 modifiers = 0;
  /// Windows will say when the mouse leaves.
  bool tracked = false;

  explicit Win32Platform(HWND window) : window(window)
  {
  }

  void open() override
  {
    // ImGui brings the clipboard and the place of input methods itself, once it knows the window.
    auto &viewport = *ImGui::GetMainViewport();
    viewport.PlatformHandle = viewport.PlatformHandleRaw = window;
  }

  void update() override
  {
    // Windows forgets to say that the first of two Shift keys came up, and some of its shortcuts swallow the Windows
    // key.
    constexpr std::pair<ImGuiKey, int> forgotten[] = {
      {ImGuiKey_LeftShift, VK_LSHIFT},
      {ImGuiKey_RightShift, VK_RSHIFT},
      {ImGuiKey_LeftSuper, VK_LWIN},
      {ImGuiKey_RightSuper, VK_RWIN},
    };
    for (auto [key, code] : forgotten) {
      if (ImGui::IsKeyDown(key) && GetAsyncKeyState(code) >= 0) {
        press(key, false);
      }
    }
  }

  ImVec2 size() const override
  {
    RECT inside{};
    GetClientRect(window, &inside);
    return {static_cast<f32>(inside.right), static_cast<f32>(inside.bottom)};
  }

  f32 scale() const override
  {
    auto dpi = GetDpiForWindow(window);
    return dpi ? static_cast<f32>(dpi) / USER_DEFAULT_SCREEN_DPI : 1;
  }

  void show(ImGuiMouseCursor wanted) override
  {
    cursor = wanted;
    // Elsewhere the pointer belongs to the program.
    if (chooses()) {
      apply();
    }
  }

  bool add(u32 message, u64 wparam, i64 lparam) override;

private:
  bool chooses() const
  {
    auto &io = ImGui::GetIO();
    return io.WantCaptureMouse && !(io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange);
  }

  void apply() const
  {
    SetCursor(cursor == ImGuiMouseCursor_None ? nullptr : LoadCursorW(nullptr, shape_of(cursor)));
  }

  void press(ImGuiKey key, bool down);
  void hold(u32 button, bool down);
};

void Win32Platform::press(ImGuiKey key, bool down)
{
  auto &io = ImGui::GetIO();
  // Control, Shift, Alt and Windows on the left side, and then the same on the right.
  static_assert(ImGuiKey_RightSuper - ImGuiKey_LeftCtrl == 7 && ImGuiKey_RightCtrl - ImGuiKey_LeftCtrl == 4);
  if (key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper) {
    auto bit = 1u << (key - ImGuiKey_LeftCtrl);
    modifiers = down ? modifiers | bit : modifiers & ~bit;
    constexpr ImGuiKey either[] = {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiMod_Super};
    auto kind = (key - ImGuiKey_LeftCtrl) % 4;
    io.AddKeyEvent(either[kind], modifiers & 0x11u << kind);
  }
  io.AddKeyEvent(key, down);
}

// Drags go on outside the window, so hold the mouse while a button is down.
void Win32Platform::hold(u32 button, bool down)
{
  if (down && !buttons && !GetCapture()) {
    SetCapture(window);
    captured = true;
  }
  buttons = down ? buttons | 1u << button : buttons & ~(1u << button);
  if (!buttons && captured) {
    captured = false;
    if (GetCapture() == window) {
      ReleaseCapture();
    }
  }
  ImGui::GetIO().AddMouseButtonEvent(static_cast<int>(button), down);
}

bool Win32Platform::add(u32 message, u64 wparam, i64 lparam)
{
  auto &io = ImGui::GetIO();
  switch (message) {
  case WM_MOUSEMOVE:
    if (!tracked) {
      TRACKMOUSEEVENT track{.cbSize = sizeof(track), .dwFlags = TME_LEAVE, .hwndTrack = window};
      tracked = TrackMouseEvent(&track);
    }
    io.AddMousePosEvent(static_cast<f32>(GET_X_LPARAM(lparam)), static_cast<f32>(GET_Y_LPARAM(lparam)));
    break;
  case WM_MOUSELEAVE:
    tracked = false;
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    break;
  case WM_LBUTTONDOWN:
  case WM_LBUTTONDBLCLK:
    hold(0, true);
    break;
  case WM_LBUTTONUP:
    hold(0, false);
    break;
  case WM_RBUTTONDOWN:
  case WM_RBUTTONDBLCLK:
    hold(1, true);
    break;
  case WM_RBUTTONUP:
    hold(1, false);
    break;
  case WM_MBUTTONDOWN:
  case WM_MBUTTONDBLCLK:
    hold(2, true);
    break;
  case WM_MBUTTONUP:
    hold(2, false);
    break;
  case WM_XBUTTONDOWN:
  case WM_XBUTTONDBLCLK:
    hold(GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? 3 : 4, true);
    break;
  case WM_XBUTTONUP:
    hold(GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? 3 : 4, false);
    break;
  case WM_MOUSEWHEEL:
    io.AddMouseWheelEvent(0, static_cast<f32>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA);
    break;
  case WM_MOUSEHWHEEL:
    io.AddMouseWheelEvent(-static_cast<f32>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA, 0);
    break;
  case WM_KEYDOWN:
  case WM_SYSKEYDOWN:
  case WM_KEYUP:
  case WM_SYSKEYUP:
    if (auto key = key_of(static_cast<u32>(wparam), static_cast<u32>(lparam >> 16) & 0xffff)) {
      bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
      if (key == ImGuiKey_PrintScreen && !down) {
        // Windows only says that it came up.
        press(key, true);
      }
      press(key, down);
    }
    break;
  case WM_CHAR:
    if (IsWindowUnicode(window)) {
      io.AddInputCharacterUTF16(static_cast<ImWchar16>(wparam));
    } else {
      auto narrow = static_cast<char>(wparam);
      wchar_t wide = 0;
      if (MultiByteToWideChar(CP_ACP, MB_PRECOMPOSED, &narrow, 1, &wide, 1)) {
        io.AddInputCharacter(wide);
      }
    }
    break;
  case WM_SETFOCUS:
    io.AddFocusEvent(true);
    break;
  case WM_KILLFOCUS:
    // ImGui forgets them by itself, but not if the focus is back before the next frame.
    for (i32 i = ImGuiKey_NamedKey_BEGIN; i < ImGuiKey_NamedKey_END; ++i) {
      auto key = static_cast<ImGuiKey>(i);
      bool modifier = i >= ImGuiKey_LeftCtrl && i <= ImGuiKey_RightSuper;
      if (modifier ? modifiers & 1u << (i - ImGuiKey_LeftCtrl) : ImGui::IsKeyDown(key)) {
        press(key, false);
      }
    }
    io.AddFocusEvent(false);
    break;
  case WM_CAPTURECHANGED:
    captured = captured && reinterpret_cast<HWND>(lparam) == window;
    break;
  case WM_SETCURSOR:
    if (LOWORD(lparam) == HTCLIENT && chooses()) {
      apply();
      return true;
    }
    break;
  default:
    break;
  }
  return false;
}

} // namespace

Result<ImGuiLayer> ImGuiLayer::create(Device &device, void *window, Format format)
{
  detail::require(IsWindow(static_cast<HWND>(window)), "ImGuiLayer needs the HWND of a window");
  return Impl::make(device, format, std::make_unique<Win32Platform>(static_cast<HWND>(window)));
}

} // namespace dazzle
