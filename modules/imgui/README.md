# Dear ImGui

`ImGuiLayer` connects [Dear ImGui](https://github.com/ocornut/imgui) to a window and a device.

1. Give it every `Event` with `add()`. Leave those to ImGui that `wants_mouse()` and `wants_keyboard()` claim.
2. Call `begin_frame()`, then any ImGui functions.
3. Call `draw()` with the frame and a target, after everything that belongs below.

`texture_id()` lets ImGui show a texture. All of this belongs on one thread.

## Without the window module

Any `HWND` will do. Hand every message to ImGui first:

```cpp
auto layer = ImGuiLayer::create(device, hwnd, format);

LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (layer && layer->add(message, wparam, lparam)) {
    return 1;
  }
  ...
}
```

With `set(DAZZLE_MODULES imgui)` the window module is neither built nor downloaded.

## With your own Dear ImGui

Set `DAZZLE_IMGUI_TARGET` to your target before adding Dazzle, which then brings no copy of its own. The target must
pass on its include folder, and be version 1.92.4 or newer.

```cmake
add_library(my_imgui STATIC ...)
target_include_directories(my_imgui PUBLIC ...)
set(DAZZLE_IMGUI_TARGET my_imgui)
add_subdirectory(dazzle)
```
