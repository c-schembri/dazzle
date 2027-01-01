#include "controllers.hpp"
#include "text.hpp"
#include <dazzle/window.hpp>
#include <windows.h>
#include <windowsx.h>
#include <imm.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

namespace dazzle {

namespace {

constexpr UINT call_message = WM_APP + 1;
constexpr wchar_t class_name[] = L"DazzleWindow";

Error last_error()
{
  return {static_cast<int>(GetLastError()), std::system_category()};
}

LPCWSTR cursor_name(Cursor cursor)
{
  switch (cursor) {
  case Cursor::hand:
    return IDC_HAND;
  case Cursor::text:
    return IDC_IBEAM;
  case Cursor::crosshair:
    return IDC_CROSS;
  case Cursor::move:
    return IDC_SIZEALL;
  case Cursor::resize_horizontal:
    return IDC_SIZEWE;
  case Cursor::resize_vertical:
    return IDC_SIZENS;
  case Cursor::wait:
    return IDC_WAIT;
  default:
    return IDC_ARROW;
  }
}

Modifiers modifiers()
{
  auto held = [](int key) {
    return GetKeyState(key) < 0;
  };
  return {held(VK_SHIFT), held(VK_CONTROL), held(VK_MENU), held(VK_LWIN) || held(VK_RWIN)};
}

struct MonitorList {
  std::vector<Monitor> items;
  std::vector<HMONITOR> handles;
};

MonitorList list_monitors()
{
  // Without this, Windows reports sizes that are scaled for old programs.
  auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  MonitorList list;
  auto add = [](HMONITOR handle, HDC, LPRECT, LPARAM data) -> BOOL {
    auto &list = *reinterpret_cast<MonitorList *>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!GetMonitorInfoW(handle, &info)) {
      return TRUE;
    }
    UINT dpi_x = 96;
    UINT dpi_y = 96;
    GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y);
    EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    auto &area = info.rcMonitor;
    Monitor monitor{
      .name = detail::narrow(info.szDevice),
      .x = area.left,
      .y = area.top,
      .width = static_cast<u32>(area.right - area.left),
      .height = static_cast<u32>(area.bottom - area.top),
      .scale = dpi_x / 96.0f,
      // Zero and one stand for the default of the display.
      .refresh_rate = mode.dmDisplayFrequency > 1 ? static_cast<f32>(mode.dmDisplayFrequency) : 60.0f,
      .primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0,
    };
    auto place = monitor.primary ? 0 : list.items.size();
    list.items.insert(list.items.begin() + place, std::move(monitor));
    list.handles.insert(list.handles.begin() + place, handle);
    return TRUE;
  };
  EnumDisplayMonitors(nullptr, nullptr, add, reinterpret_cast<LPARAM>(&list));
  SetThreadDpiAwarenessContext(previous);
  return list;
}

// Runs inside the window's thread while the caller waits.
struct Call {
  void (*run)(void *data);
  void *data;
};

} // namespace

std::vector<Monitor> monitors()
{
  return list_monitors().items;
}

struct Window::Impl {
  WindowOptions options;
  HWND window = nullptr;
  std::thread thread;

  mutable std::mutex mutex;
  mutable std::condition_variable arrived;
  std::vector<Event> events;

  std::atomic<u32> width = 0;
  std::atomic<u32> height = 0;
  std::atomic<f32> scale = 1;
  std::atomic<bool> focused = false;
  std::atomic<bool> minimized = false;
  std::atomic<WindowMode> mode = WindowMode::windowed;

  // Only the window's thread touches the rest.
  std::bitset<static_cast<std::size_t>(Key::count)> keys;
  std::bitset<static_cast<std::size_t>(MouseButton::count)> buttons;
  WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
  Cursor cursor = Cursor::arrow;
  bool wants_capture = false;
  bool captured = false;
  POINT resting{};
  bool tracking = false;
  bool text_input = false;
  HIMC input_context = nullptr;
  POINT text_place{};
  wchar_t high_surrogate = 0;

  ~Impl()
  {
    if (window) {
      PostMessageW(window, WM_APP, 0, 0);
    }
    if (thread.joinable()) {
      thread.join();
    }
  }

  template <class F>
  void call(F &&body) const
  {
    Call request{
      [](void *data) {
        (*static_cast<std::remove_reference_t<F> *>(data))();
      },
      &body};
    SendMessageW(window, call_message, 0, reinterpret_cast<LPARAM>(&request));
  }

  void push(Event event)
  {
    event.time = time_ns();
    {
      std::scoped_lock lock(mutex);
      if (event.type == EventType::mouse_move && !events.empty() && events.back().type == EventType::mouse_move) {
        events.back() = std::move(event);
      } else {
        events.push_back(std::move(event));
      }
    }
    arrived.notify_all();
  }

  Result<void> open();
  void pump();
  static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
  LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);
  void key(UINT message, WPARAM wparam, LPARAM lparam);
  void press(MouseButton button, bool down, LPARAM lparam);
  void release_all();
  void apply_capture();
  void apply_mode(WindowMode next, u32 monitor);
  void character(wchar_t unit);
  void composition(LPARAM flags);
  void place_text_input();
};

Result<void> Window::Impl::open()
{
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  auto instance = GetModuleHandleW(nullptr);
  WNDCLASSEXW type{sizeof(type)};
  type.lpfnWndProc = procedure;
  type.hInstance = instance;
  type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  type.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  type.lpszClassName = class_name;
  // The first icon of the program, if it has one.
  type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return fail(last_error());
  }
  DWORD style = WS_OVERLAPPEDWINDOW;
  if (!options.resizable) {
    style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
  }
  auto title = detail::widen(options.title);
  CreateWindowExW(
    options.accept_drops ? WS_EX_ACCEPTFILES : 0,
    class_name,
    title.c_str(),
    style,
    CW_USEDEFAULT,
    CW_USEDEFAULT,
    CW_USEDEFAULT,
    CW_USEDEFAULT,
    nullptr,
    nullptr,
    instance,
    this);
  if (!window) {
    return fail(last_error());
  }
  detail::listen_to_controllers();
  // The display, and so the scale, is only known now.
  auto dpi = GetDpiForWindow(window);
  scale = dpi / 96.0f;
  RECT area{0, 0, MulDiv(options.width, dpi, 96), MulDiv(options.height, dpi, 96)};
  AdjustWindowRectExForDpi(&area, style, FALSE, 0, dpi);
  SetWindowPos(
    window,
    nullptr,
    0,
    0,
    area.right - area.left,
    area.bottom - area.top,
    SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  // Input methods stay out of the way until text is asked for.
  input_context = ImmAssociateContext(window, nullptr);
  if (options.mode == WindowMode::borderless) {
    apply_mode(WindowMode::borderless, ~0u);
  }
  if (options.visible) {
    ShowWindow(window, SW_SHOW);
  }
  {
    // What happened so far only repeats what the window can be asked for.
    std::scoped_lock lock(mutex);
    std::erase_if(events, [](const Event &event) {
      return event.type == EventType::resize;
    });
  }
  return {};
}

void Window::Impl::pump()
{
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
}

LRESULT CALLBACK Window::Impl::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (message == WM_NCCREATE) {
    auto *impl = static_cast<Impl *>(reinterpret_cast<CREATESTRUCTW *>(lparam)->lpCreateParams);
    impl->window = window;
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(impl));
  }
  auto *impl = reinterpret_cast<Impl *>(GetWindowLongPtrW(window, GWLP_USERDATA));
  return impl ? impl->handle(message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}

void Window::Impl::key(UINT message, WPARAM wparam, LPARAM lparam)
{
  auto flags = HIWORD(lparam);
  u32 code = LOBYTE(flags);
  if (!code) {
    // Media keys and programs that send input leave the place out.
    code = MapVirtualKeyW(static_cast<UINT>(wparam), MAPVK_VK_TO_VSC);
  }
  if (flags & KF_EXTENDED) {
    code |= 0x100;
  }
  // Num Lock and Pause carry each other's extended flag.
  if (wparam == VK_PAUSE) {
    code = static_cast<u32>(Key::pause);
  } else if (wparam == VK_NUMLOCK) {
    code = static_cast<u32>(Key::num_lock);
  }
  if (!code || code >= keys.size()) {
    return;
  }
  bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
  bool repeat = down && keys[code];
  // Print Screen only ever reports that it came up.
  if (!down && !keys[code]) {
    push({.type = EventType::key_down, .key = static_cast<Key>(code), .modifiers = modifiers()});
  }
  keys[code] = down;
  push({
    .type = down ? EventType::key_down : EventType::key_up,
    .key = static_cast<Key>(code),
    .repeat = repeat,
    .modifiers = modifiers(),
  });
}

void Window::Impl::press(MouseButton button, bool down, LPARAM lparam)
{
  auto index = static_cast<std::size_t>(button);
  if (buttons[index] == down) {
    return;
  }
  // Keep getting events when a drag leaves the window.
  if (down && buttons.none()) {
    SetCapture(window);
  }
  buttons[index] = down;
  push({
    .type = down ? EventType::mouse_down : EventType::mouse_up,
    .button = button,
    .modifiers = modifiers(),
    .x = static_cast<f32>(GET_X_LPARAM(lparam)),
    .y = static_cast<f32>(GET_Y_LPARAM(lparam)),
  });
  if (!down && buttons.none()) {
    ReleaseCapture();
  }
}

void Window::Impl::release_all()
{
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (keys[i]) {
      keys[i] = false;
      push({.type = EventType::key_up, .key = static_cast<Key>(i)});
    }
  }
  for (std::size_t i = 0; i < buttons.size(); ++i) {
    if (buttons[i]) {
      buttons[i] = false;
      push({.type = EventType::mouse_up, .button = static_cast<MouseButton>(i)});
    }
  }
}

void Window::Impl::apply_capture()
{
  bool wanted = wants_capture && focused && !minimized;
  if (wanted == captured) {
    return;
  }
  captured = wanted;
  RAWINPUTDEVICE mouse{1, 2, wanted ? 0u : RIDEV_REMOVE, wanted ? window : nullptr};
  RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
  if (wanted) {
    GetCursorPos(&resting);
    RECT place{resting.x, resting.y, resting.x + 1, resting.y + 1};
    ClipCursor(&place);
    SetCursor(nullptr);
  } else {
    ClipCursor(nullptr);
    SetCursorPos(resting.x, resting.y);
    SetCursor(cursor == Cursor::none ? nullptr : LoadCursorW(nullptr, cursor_name(cursor)));
  }
}

void Window::Impl::apply_mode(WindowMode next, u32 index)
{
  auto style = GetWindowLongPtrW(window, GWL_STYLE);
  DWORD frame = options.resizable ? WS_OVERLAPPEDWINDOW : WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
  if (next == WindowMode::borderless) {
    if (mode == WindowMode::windowed) {
      GetWindowPlacement(window, &placement);
    }
    auto handle = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    auto list = list_monitors();
    if (index < list.handles.size()) {
      handle = list.handles[index];
    }
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(handle, &info);
    auto &area = info.rcMonitor;
    mode = next;
    SetWindowLongPtrW(window, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
    SetWindowPos(
      window,
      HWND_TOP,
      area.left,
      area.top,
      area.right - area.left,
      area.bottom - area.top,
      SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  } else if (mode == WindowMode::borderless) {
    mode = next;
    bool visible = (style & WS_VISIBLE) != 0;
    SetWindowLongPtrW(window, GWL_STYLE, style | frame);
    if (!visible) {
      placement.showCmd = SW_HIDE;
    }
    SetWindowPlacement(window, &placement);
    SetWindowPos(
      window,
      nullptr,
      0,
      0,
      0,
      0,
      SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  }
}

void Window::Impl::character(wchar_t unit)
{
  // Characters beyond the first plane arrive in two halves.
  if (IS_HIGH_SURROGATE(unit)) {
    high_surrogate = unit;
    return;
  }
  wchar_t units[] = {high_surrogate, unit};
  bool pair = high_surrogate && IS_LOW_SURROGATE(unit);
  high_surrogate = 0;
  if (!pair && (unit < 32 || unit == 127 || IS_LOW_SURROGATE(unit))) {
    return;
  }
  auto text = pair ? std::wstring_view(units, 2) : std::wstring_view(units + 1, 1);
  push({.type = EventType::text, .text = detail::narrow(text)});
}

void Window::Impl::composition(LPARAM flags)
{
  if (!(flags & GCS_COMPSTR)) {
    return;
  }
  auto context = ImmGetContext(window);
  auto bytes = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
  std::wstring text(std::max(0L, bytes) / sizeof(wchar_t), L'\0');
  if (bytes > 0) {
    ImmGetCompositionStringW(context, GCS_COMPSTR, text.data(), bytes);
  }
  ImmReleaseContext(window, context);
  push({.type = EventType::composition, .text = detail::narrow(text)});
}

void Window::Impl::place_text_input()
{
  auto context = ImmGetContext(window);
  if (!context) {
    return;
  }
  COMPOSITIONFORM composition{CFS_POINT, text_place, {}};
  ImmSetCompositionWindow(context, &composition);
  CANDIDATEFORM candidates{0, CFS_CANDIDATEPOS, text_place, {}};
  ImmSetCandidateWindow(context, &candidates);
  ImmReleaseContext(window, context);
}

LRESULT Window::Impl::handle(UINT message, WPARAM wparam, LPARAM lparam)
{
  switch (message) {
  case call_message: {
    auto &request = *reinterpret_cast<Call *>(lparam);
    request.run(request.data);
    return 0;
  }
  case WM_APP:
    DestroyWindow(window);
    return 0;
  case WM_DESTROY:
    wants_capture = false;
    apply_capture();
    if (input_context) {
      ImmAssociateContext(window, input_context);
    }
    PostQuitMessage(0);
    return 0;
  case WM_CLOSE:
    push({.type = EventType::close});
    return 0;
  case WM_ERASEBKGND:
    // Clearing between frames would flicker.
    return 1;
  case WM_GETMINMAXINFO: {
    auto dpi = GetDpiForWindow(window);
    RECT area{0, 0, MulDiv(options.minimum_width, dpi, 96), MulDiv(options.minimum_height, dpi, 96)};
    AdjustWindowRectExForDpi(&area, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE, 0, dpi);
    reinterpret_cast<MINMAXINFO *>(lparam)->ptMinTrackSize = {area.right - area.left, area.bottom - area.top};
    return 0;
  }
  case WM_SIZE: {
    bool hidden = wparam == SIZE_MINIMIZED;
    u32 next_width = hidden ? 0 : LOWORD(lparam);
    u32 next_height = hidden ? 0 : HIWORD(lparam);
    if (hidden != minimized) {
      minimized = hidden;
      push({.type = hidden ? EventType::minimize : EventType::restore});
    }
    if (next_width != width || next_height != height) {
      width = next_width;
      height = next_height;
      push({.type = EventType::resize, .width = next_width, .height = next_height});
    }
    apply_capture();
    return 0;
  }
  case WM_DPICHANGED: {
    scale = LOWORD(wparam) / 96.0f;
    push({.type = EventType::scale, .scale = scale});
    if (mode == WindowMode::windowed) {
      auto &area = *reinterpret_cast<RECT *>(lparam);
      SetWindowPos(
        window,
        nullptr,
        area.left,
        area.top,
        area.right - area.left,
        area.bottom - area.top,
        SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return 0;
  }
  case WM_SETFOCUS:
    focused = true;
    push({.type = EventType::focus});
    apply_capture();
    return 0;
  case WM_KILLFOCUS:
    focused = false;
    release_all();
    apply_capture();
    detail::rest_controllers();
    push({.type = EventType::blur});
    return 0;
  case WM_KEYDOWN:
  case WM_KEYUP:
    key(message, wparam, lparam);
    return 0;
  case WM_SYSKEYDOWN:
  case WM_SYSKEYUP:
    key(message, wparam, lparam);
    // Windows still has to see these for Alt+F4 and the like.
    break;
  case WM_SYSCOMMAND:
    // Alt on its own would open a menu that is not there and freeze input.
    if ((wparam & 0xfff0) == SC_KEYMENU) {
      return 0;
    }
    break;
  case WM_CHAR:
    character(static_cast<wchar_t>(wparam));
    return 0;
  case WM_IME_STARTCOMPOSITION:
    place_text_input();
    // The program draws the unfinished text itself.
    return 0;
  case WM_IME_COMPOSITION:
    composition(lparam);
    break;
  case WM_IME_ENDCOMPOSITION:
    push({.type = EventType::composition});
    break;
  case WM_MOUSEMOVE:
    if (!tracking) {
      TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, window, 0};
      tracking = TrackMouseEvent(&leave) != FALSE;
    }
    if (!captured) {
      push({
        .type = EventType::mouse_move,
        .modifiers = modifiers(),
        .x = static_cast<f32>(GET_X_LPARAM(lparam)),
        .y = static_cast<f32>(GET_Y_LPARAM(lparam)),
      });
    }
    return 0;
  case WM_MOUSELEAVE:
    tracking = false;
    push({.type = EventType::mouse_leave});
    return 0;
  case WM_LBUTTONDOWN:
  case WM_LBUTTONUP:
    press(MouseButton::left, message == WM_LBUTTONDOWN, lparam);
    return 0;
  case WM_RBUTTONDOWN:
  case WM_RBUTTONUP:
    press(MouseButton::right, message == WM_RBUTTONDOWN, lparam);
    return 0;
  case WM_MBUTTONDOWN:
  case WM_MBUTTONUP:
    press(MouseButton::middle, message == WM_MBUTTONDOWN, lparam);
    return 0;
  case WM_XBUTTONDOWN:
  case WM_XBUTTONUP:
    press(HIWORD(wparam) == XBUTTON1 ? MouseButton::back : MouseButton::forward, message == WM_XBUTTONDOWN, lparam);
    return TRUE;
  case WM_MOUSEWHEEL:
  case WM_MOUSEHWHEEL: {
    auto steps = static_cast<f32>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA;
    bool vertical = message == WM_MOUSEWHEEL;
    push({
      .type = EventType::wheel,
      .modifiers = modifiers(),
      .x = vertical ? 0 : steps,
      .y = vertical ? steps : 0,
    });
    return 0;
  }
  case WM_INPUT: {
    RAWINPUT input{};
    UINT size = sizeof(input);
    auto read = GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER));
    auto &mouse = input.data.mouse;
    bool moved = read != static_cast<UINT>(-1) && input.header.dwType == RIM_TYPEMOUSE &&
      !(mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && (mouse.lLastX || mouse.lLastY);
    if (captured && moved) {
      push({
        .type = EventType::mouse_delta,
        .x = static_cast<f32>(mouse.lLastX),
        .y = static_cast<f32>(mouse.lLastY),
      });
    }
    detail::add_controller_input(reinterpret_cast<void *>(lparam));
    break;
  }
  case WM_SETCURSOR:
    if (LOWORD(lparam) == HTCLIENT) {
      bool hidden = captured || cursor == Cursor::none;
      SetCursor(hidden ? nullptr : LoadCursorW(nullptr, cursor_name(cursor)));
      return TRUE;
    }
    break;
  case WM_DROPFILES: {
    auto files = reinterpret_cast<HDROP>(wparam);
    auto count = DragQueryFileW(files, 0xffffffff, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
      std::wstring path(DragQueryFileW(files, i, nullptr, 0), L'\0');
      DragQueryFileW(files, i, path.data(), static_cast<UINT>(path.size()) + 1);
      push({.type = EventType::drop, .text = detail::narrow(path)});
    }
    DragFinish(files);
    return 0;
  }
  default:
    break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

Result<Window> Window::create(const WindowOptions &options)
{
  auto impl = std::make_unique<Impl>();
  impl->options = options;
  std::promise<Result<void>> opened;
  auto result = opened.get_future();
  impl->thread = std::thread([impl = impl.get(), &opened] {
    auto open = impl->open();
    bool ok = open.has_value();
    opened.set_value(std::move(open));
    if (ok) {
      impl->pump();
    }
  });
  if (auto open = result.get(); !open) {
    return fail(open.error());
  }
  return Window(std::move(impl));
}

Window::Window(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

Window::~Window() = default;
Window::Window(Window &&) noexcept = default;
Window &Window::operator=(Window &&) noexcept = default;

std::vector<Event> Window::take_events()
{
  std::scoped_lock lock(impl_->mutex);
  return std::exchange(impl_->events, {});
}

bool Window::wait_events(u32 milliseconds) const
{
  std::unique_lock lock(impl_->mutex);
  return impl_->arrived.wait_for(lock, std::chrono::milliseconds(milliseconds), [this] {
    return !impl_->events.empty();
  });
}

u32 Window::width() const noexcept
{
  return impl_->width;
}

u32 Window::height() const noexcept
{
  return impl_->height;
}

f32 Window::scale() const noexcept
{
  return impl_->scale;
}

bool Window::focused() const noexcept
{
  return impl_->focused;
}

bool Window::minimized() const noexcept
{
  return impl_->minimized;
}

WindowMode Window::mode() const noexcept
{
  return impl_->mode;
}

void *Window::native_handle() const noexcept
{
  return impl_->window;
}

void Window::set_title(std::string_view title)
{
  auto text = detail::widen(title);
  impl_->call([&] {
    SetWindowTextW(impl_->window, text.c_str());
  });
}

void Window::set_visible(bool visible)
{
  impl_->call([&] {
    ShowWindow(impl_->window, visible ? SW_SHOW : SW_HIDE);
  });
}

void Window::set_size(u32 width, u32 height)
{
  impl_->call([&] {
    auto window = impl_->window;
    auto dpi = GetDpiForWindow(window);
    RECT area{0, 0, MulDiv(width, dpi, 96), MulDiv(height, dpi, 96)};
    AdjustWindowRectExForDpi(&area, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE, 0, dpi);
    SetWindowPos(
      window,
      nullptr,
      0,
      0,
      area.right - area.left,
      area.bottom - area.top,
      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  });
}

void Window::set_mode(WindowMode mode, u32 monitor)
{
  impl_->call([&] {
    impl_->apply_mode(mode, monitor);
  });
}

void Window::set_cursor(Cursor cursor)
{
  impl_->call([&] {
    impl_->cursor = cursor;
    // Takes effect now rather than with the next movement.
    POINT point{};
    GetCursorPos(&point);
    if (WindowFromPoint(point) == impl_->window && !impl_->captured) {
      SetCursor(cursor == Cursor::none ? nullptr : LoadCursorW(nullptr, cursor_name(cursor)));
    }
  });
}

void Window::capture_mouse(bool capture)
{
  impl_->call([&] {
    impl_->wants_capture = capture;
    impl_->apply_capture();
  });
}

void Window::begin_text_input(i32 x, i32 y, i32 height)
{
  impl_->call([&] {
    impl_->text_place = {x, y + height};
    if (!impl_->text_input) {
      impl_->text_input = true;
      ImmAssociateContext(impl_->window, impl_->input_context);
    }
    impl_->place_text_input();
  });
}

void Window::end_text_input()
{
  impl_->call([&] {
    if (impl_->text_input) {
      impl_->text_input = false;
      ImmAssociateContext(impl_->window, nullptr);
    }
  });
}

std::string Window::clipboard() const
{
  std::string text;
  impl_->call([&] {
    if (!OpenClipboard(impl_->window)) {
      return;
    }
    if (auto data = GetClipboardData(CF_UNICODETEXT)) {
      if (auto *units = static_cast<const wchar_t *>(GlobalLock(data))) {
        text = detail::narrow(units);
        GlobalUnlock(data);
      }
    }
    CloseClipboard();
  });
  return text;
}

Result<void> Window::set_clipboard(std::string_view text)
{
  auto units = detail::widen(text);
  auto bytes = (units.size() + 1) * sizeof(wchar_t);
  Result<void> result = fail(Errc::window_closed);
  impl_->call([&] {
    auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) {
      result = fail(Errc::out_of_memory);
      return;
    }
    memcpy(GlobalLock(memory), units.c_str(), bytes);
    GlobalUnlock(memory);
    bool stored = false;
    if (OpenClipboard(impl_->window)) {
      EmptyClipboard();
      // The system owns the memory from here on.
      stored = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
      CloseClipboard();
    }
    if (stored) {
      result = {};
    } else {
      result = fail(last_error());
      GlobalFree(memory);
    }
  });
  return result;
}

} // namespace dazzle
