#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dazzle/gpu.hpp>
#include <dazzle/imgui.hpp>
#include <imgui.h>
#include <Windows.h>
#include <algorithm>
#include <cstdlib>

using namespace dazzle;

TEST_CASE("ImGui draws text, reacts to the mouse and types")
{
  auto device = Device::create({.software = std::getenv("DAZZLE_TEST_SOFTWARE") != nullptr, .validation = true});
  auto window = Window::create({.title = "Dazzle test", .width = 400, .height = 300, .visible = false});
  REQUIRE(device);
  REQUIRE(window);
  if (!device || !window) {
    return;
  }
  auto width = window->width();
  auto height = window->height();
  auto target = device->create_texture({.width = width, .height = height, .target = true});
  REQUIRE(target);
  {
    auto layer = ImGuiLayer::create(*device, *window, Format::rgba8_unorm);
    REQUIRE(layer);
    if (!target || !layer) {
      return;
    }
    u32 clicks = 0;
    char typed[32]{};
    Readback picture;
    for (u32 i = 0; i < 12; ++i) {
      // Press the button in the third frame and let go in the fifth.
      layer->add({.type = EventType::mouse_move, .x = 50, .y = 30});
      if (i == 3 || i == 5) {
        layer->add({.type = i == 3 ? EventType::mouse_down : EventType::mouse_up, .button = MouseButton::left});
      }
      if (i == 9) {
        layer->add({.type = EventType::text, .text = "h\xc3\xa9"});
      }
      layer->begin_frame();
      ImGui::SetNextWindowPos({0, 0});
      ImGui::SetNextWindowSize({static_cast<f32>(width), static_cast<f32>(height)});
      ImGui::Begin("Test", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
      if (ImGui::Button("Button", {200, 60})) {
        ++clicks;
      }
      if (i == 7) {
        ImGui::SetKeyboardFocusHere();
      }
      ImGui::InputText("Name", typed, sizeof(typed));
      ImGui::End();

      auto frame = device->begin_frame();
      REQUIRE(frame);
      if (!frame) {
        return;
      }
      {
        auto clear = frame->render({.name = "Clear", .colors = {{.texture = *target}}});
      }
      layer->draw(*frame, *target);
      picture = frame->read_back(*target);
      CHECK(device->submit(std::move(*frame)));
    }
    CHECK(clicks == 1);
    CHECK(std::string_view(typed) == "h\xc3\xa9");
    CHECK(layer->wants_mouse());
    CHECK(device->wait_idle());
    auto pixels = device->read(picture);
    REQUIRE(pixels);
    if (pixels) {
      // Letters are nearly white, which nothing else here is.
      u32 bright = 0;
      for (std::size_t i = 0; i < pixels->size(); i += 4) {
        bright += static_cast<u32>((*pixels)[i]) > 230;
      }
      CHECK(bright > 50);
      CHECK(bright < width * height / 10);
      if (auto *path = std::getenv("DAZZLE_TEST_PICTURE")) {
        CHECK(save_png(path, *pixels, width, height));
      }
    }
  }
  CHECK(device->wait_idle());
  CHECK(device->validation_errors() == 0);
}

namespace {

// A window as a program without the window module makes it. Hands everything to ImGui first.
struct PlainWindow {
  HWND handle = nullptr;
  ImGuiLayer *layer = nullptr;

  PlainWindow()
  {
    WNDCLASSW type{};
    type.lpfnWndProc = [](HWND handle, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
      auto *self = reinterpret_cast<PlainWindow *>(GetWindowLongPtrW(handle, GWLP_USERDATA));
      if (self && self->layer && self->layer->add(message, wparam, lparam)) {
        return 1;
      }
      return DefWindowProcW(handle, message, wparam, lparam);
    };
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"Dazzle plain test";
    RegisterClassW(&type);
    handle = CreateWindowExW(
      0,
      type.lpszClassName,
      L"Dazzle test",
      WS_POPUP,
      0,
      0,
      400,
      300,
      nullptr,
      nullptr,
      type.hInstance,
      nullptr);
    SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  }

  ~PlainWindow()
  {
    DestroyWindow(handle);
  }

  LRESULT send(UINT message, WPARAM wparam = 0, LPARAM lparam = 0) const
  {
    return SendMessageW(handle, message, wparam, lparam);
  }

  void key(u32 code, bool down, u32 scan = 0) const
  {
    send(down ? WM_KEYDOWN : WM_KEYUP, code, static_cast<LPARAM>(scan << 16 | (down ? 1u : 0xc0000001u)));
  }
};

} // namespace

TEST_CASE("ImGui works in a window of the program")
{
  auto device = Device::create({.software = std::getenv("DAZZLE_TEST_SOFTWARE") != nullptr, .validation = true});
  REQUIRE(device);
  if (!device) {
    return;
  }
  PlainWindow window;
  REQUIRE(window.handle);
  auto target = device->create_texture({.width = 400, .height = 300, .target = true});
  auto layer = ImGuiLayer::create(*device, window.handle, Format::rgba8_unorm);
  REQUIRE(target);
  REQUIRE(layer);
  if (!target || !layer) {
    return;
  }
  window.layer = &*layer;
  u32 clicks = 0;
  char typed[32]{};
  auto inside = MAKELPARAM(50, 30);
  for (u32 i = 0; i < 24; ++i) {
    switch (i) {
    case 2:
      window.send(WM_SETFOCUS);
      window.send(WM_MOUSEMOVE, 0, inside);
      break;
    case 4:
      window.send(WM_LBUTTONDOWN, MK_LBUTTON, inside);
      CHECK(GetCapture() == window.handle);
      break;
    case 6:
      window.send(WM_LBUTTONUP, 0, inside);
      CHECK(!GetCapture());
      break;
    case 10:
      window.send(WM_CHAR, L'h');
      window.send(WM_CHAR, 0xe9);
      window.send(WM_CHAR, L'x');
      break;
    case 12:
      window.key(VK_BACK, true);
      window.key(VK_BACK, false);
      break;
    case 14:
      CHECK(std::string_view(typed) == "h\xc3\xa9");
      // Select everything, which the next letter replaces.
      window.key(VK_CONTROL, true);
      window.key('A', true);
      break;
    case 16:
      window.key('A', false);
      window.key(VK_CONTROL, false);
      break;
    case 18:
      window.send(WM_CHAR, L'z');
      break;
    case 22:
      window.send(WM_SETFOCUS);
      window.send(WM_MOUSEMOVE, 0, inside);
      break;
    case 20:
      // Both Control keys. Letting go of one leaves the other.
      window.key(VK_CONTROL, true);
      window.key(VK_CONTROL, true, KF_EXTENDED);
      window.key(VK_CONTROL, false);
      break;
    default:
      break;
    }
    layer->begin_frame();
    if (i == 21) {
      CHECK(ImGui::GetIO().KeyCtrl);
      CHECK(ImGui::IsKeyDown(ImGuiKey_RightCtrl));
      CHECK(!ImGui::IsKeyDown(ImGuiKey_LeftCtrl));
      // Whoever loses the focus never learns that a key came up.
      window.send(WM_KILLFOCUS);
    }
    if (i == 23) {
      CHECK(!ImGui::GetIO().KeyCtrl);
    }
    CHECK(ImGui::GetIO().DisplaySize.x == 400);
    CHECK(ImGui::GetIO().DisplaySize.y == 300);
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({400, 300});
    ImGui::Begin("Test", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
    if (ImGui::Button("Button", {200, 60})) {
      ++clicks;
    }
    if (i == 7) {
      ImGui::SetKeyboardFocusHere();
    }
    ImGui::InputText("Name", typed, sizeof(typed));
    ImGui::End();
    auto frame = device->begin_frame();
    REQUIRE(frame);
    if (!frame) {
      return;
    }
    {
      auto clear = frame->render({.name = "Clear", .colors = {{.texture = *target}}});
    }
    layer->draw(*frame, *target);
    CHECK(device->submit(std::move(*frame)));
  }
  CHECK(clicks == 1);
  CHECK(std::string_view(typed) == "z");
  CHECK(layer->wants_mouse());
  // ImGui shapes the pointer inside the window, and leaves its edges to Windows.
  CHECK(window.send(WM_SETCURSOR, reinterpret_cast<WPARAM>(window.handle), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)) == 1);
  CHECK(!layer->add(WM_SETCURSOR, reinterpret_cast<u64>(window.handle), MAKELPARAM(HTLEFT, WM_MOUSEMOVE)));
  window.layer = nullptr;
  CHECK(device->wait_idle());
  CHECK(device->validation_errors() == 0);
}
