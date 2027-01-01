#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dazzle/limiter.hpp>
#include <dazzle/window.hpp>
#include <windows.h>
#include <algorithm>
#include <thread>

using namespace dazzle;

namespace {

// Hidden windows never take the focus or the keyboard of whoever runs the tests.
WindowOptions hidden()
{
  return {.title = "Dazzle test", .width = 400, .height = 300, .visible = false};
}

std::vector<Event> send(Window &window, UINT message, WPARAM wparam, LPARAM lparam)
{
  (void)window.take_events();
  SendMessageW(static_cast<HWND>(window.native_handle()), message, wparam, lparam);
  return window.take_events();
}

} // namespace

TEST_CASE("a window opens at the requested size and closes only when told")
{
  auto window = Window::create(hidden());
  REQUIRE(window);
  if (!window) {
    return;
  }
  CHECK(window->width() == static_cast<u32>(400 * window->scale() + 0.5f));
  CHECK(window->height() == static_cast<u32>(300 * window->scale() + 0.5f));
  auto events = send(*window, WM_CLOSE, 0, 0);
  REQUIRE(events.size() == 1);
  CHECK(events[0].type == EventType::close);
  CHECK(events[0].time > 0);
  CHECK(IsWindow(static_cast<HWND>(window->native_handle())));
  window->set_size(500, 350);
  CHECK(window->width() == static_cast<u32>(500 * window->scale() + 0.5f));
  events = window->take_events();
  REQUIRE_FALSE(events.empty());
  CHECK(events.back().type == EventType::resize);
  CHECK(events.back().width == window->width());
}

TEST_CASE("keys are reported by place, with repeats, and come up when the focus goes")
{
  auto window = Window::create(hidden());
  REQUIRE(window);
  if (!window) {
    return;
  }
  auto down = send(*window, WM_KEYDOWN, 'W', 0x11 << 16);
  REQUIRE(down.size() == 1);
  CHECK(down[0].type == EventType::key_down);
  CHECK(down[0].key == Key::w);
  CHECK_FALSE(down[0].repeat);
  auto again = send(*window, WM_KEYDOWN, 'W', (0x11 << 16) | (1 << 30));
  REQUIRE(again.size() == 1);
  CHECK(again[0].repeat);
  auto arrow = send(*window, WM_KEYDOWN, VK_UP, (0x48 << 16) | (KF_EXTENDED << 16));
  REQUIRE(arrow.size() == 1);
  CHECK(arrow[0].key == Key::up);

  InputState input;
  input.add(down[0]);
  input.add(arrow[0]);
  CHECK(input.down(Key::w));
  CHECK(input.pressed(Key::up));
  for (auto &event : send(*window, WM_KILLFOCUS, 0, 0)) {
    input.add(event);
  }
  CHECK_FALSE(input.down(Key::w));
  CHECK_FALSE(input.down(Key::up));
}

TEST_CASE("text joins surrogate pairs and leaves out control characters")
{
  auto window = Window::create(hidden());
  REQUIRE(window);
  if (!window) {
    return;
  }
  CHECK(send(*window, WM_CHAR, '\b', 0).empty());
  CHECK(send(*window, WM_CHAR, 0xd83d, 0).empty());
  auto events = send(*window, WM_CHAR, 0xde00, 0);
  REQUIRE(events.size() == 1);
  CHECK(events[0].text == "\xf0\x9f\x98\x80");
}

TEST_CASE("the mouse reports buttons, wheel and only the latest position")
{
  auto window = Window::create(hidden());
  REQUIRE(window);
  if (!window) {
    return;
  }
  (void)window->take_events();
  auto handle = static_cast<HWND>(window->native_handle());
  SendMessageW(handle, WM_MOUSEMOVE, 0, MAKELPARAM(10, 20));
  SendMessageW(handle, WM_MOUSEMOVE, 0, MAKELPARAM(-5, 30));
  SendMessageW(handle, WM_MOUSEMOVE, 0, MAKELPARAM(-6, 31));
  auto events = window->take_events();
  // The real pointer is elsewhere, so Windows may report at any moment that it left.
  std::vector<Event> moves;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].type == EventType::mouse_move) {
      CHECK((i == 0 || events[i - 1].type != EventType::mouse_move));
      moves.push_back(events[i]);
    }
  }
  REQUIRE_FALSE(moves.empty());
  CHECK(moves.back().x == -6);
  CHECK(moves.back().y == 31);
  auto wheel = send(*window, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
  REQUIRE(wheel.size() == 1);
  CHECK(wheel[0].y == -1);
}

TEST_CASE("any thread may use a window while another waits for events")
{
  auto window = Window::create(hidden());
  REQUIRE(window);
  if (!window) {
    return;
  }
  (void)window->take_events();
  CHECK_FALSE(window->wait_events(1));
  std::thread other([&] {
    for (u32 i = 0; i < 50; ++i) {
      window->set_title("Title " + std::to_string(i));
      window->set_size(300 + i, 300);
    }
  });
  CHECK(window->wait_events(5000));
  other.join();
  wchar_t title[32]{};
  GetWindowTextW(static_cast<HWND>(window->native_handle()), title, 32);
  CHECK(std::wstring_view(title) == L"Title 49");
}

TEST_CASE("borderless covers the display and returns to the old place")
{
  auto window = Window::create(hidden());
  auto displays = monitors();
  REQUIRE(window);
  REQUIRE_FALSE(displays.empty());
  if (!window || displays.empty()) {
    return;
  }
  CHECK(displays[0].primary);
  auto width = window->width();
  auto height = window->height();
  window->set_mode(WindowMode::borderless, 0);
  CHECK(window->mode() == WindowMode::borderless);
  CHECK(window->width() == displays[0].width);
  CHECK(window->height() == displays[0].height);
  window->set_mode(WindowMode::windowed);
  CHECK(window->width() == width);
  CHECK(window->height() == height);
  CHECK_FALSE(IsWindowVisible(static_cast<HWND>(window->native_handle())));
}

TEST_CASE("empty controller places give nothing")
{
  CHECK_FALSE(read_gamepad(gamepad_limit));
}

TEST_CASE("the limiter keeps a steady rate and does not catch up")
{
  FrameLimiter limiter(200);
  limiter.wait();
  auto begin = time_ns();
  for (u32 i = 0; i < 40; ++i) {
    limiter.wait();
  }
  auto milliseconds = static_cast<f64>(time_ns() - begin) / 1e6;
  // A busy computer may make it late, but never early.
  CHECK(milliseconds > 199);
  CHECK(milliseconds < 400);
  // After a long round the next one still takes its time.
  auto pause = time_ns() + 50'000'000;
  while (time_ns() < pause) {
  }
  limiter.wait();
  begin = time_ns();
  limiter.wait();
  CHECK(static_cast<f64>(time_ns() - begin) / 1e6 > 4.9);
  limiter.set_rate(0);
  begin = time_ns();
  for (u32 i = 0; i < 1000; ++i) {
    limiter.wait();
  }
  CHECK(static_cast<f64>(time_ns() - begin) / 1e6 < 50);
}
