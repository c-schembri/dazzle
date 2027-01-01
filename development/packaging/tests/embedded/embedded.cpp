#include <dazzle>
#include <Windows.h>
#include <imgui.h>

#ifdef DAZZLE_HAS_WINDOW
#error "The window module came along"
#endif

int main()
{
  auto window = CreateWindowExW(0, L"STATIC", L"Test", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
  // WARP is not beside this program, and the one inside Windows may be too old. Running is for the other tests.
  auto device = dazzle::Device::create();
  if (!device) {
    return 0;
  }
  auto layer = dazzle::ImGuiLayer::create(*device, window, dazzle::Format::rgba8_unorm);
  if (!layer) {
    return 1;
  }
  layer->add(WM_MOUSEMOVE, 0, 0);
  layer->begin_frame();
  // The context that Dazzle made is the one that this program sees, so both use the same copy.
  ImGui::Text("Hello");
  ImGui::EndFrame();
  return ImGui::GetIO().BackendPlatformUserData ? 0 : 2;
}
