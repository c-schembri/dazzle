#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dazzle/gpu.hpp>
#include <dazzle/imgui.hpp>
#include <imgui.h>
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
