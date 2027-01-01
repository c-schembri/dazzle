# Dear ImGui

`ImGuiLayer` connects [Dear ImGui](https://github.com/ocornut/imgui) to a window and a device.

1. Give it every `Event` with `add()`. Leave those to ImGui that `wants_mouse()` and `wants_keyboard()` claim.
2. Call `begin_frame()`, then any ImGui functions.
3. Call `draw()` with the frame and a target, after everything that belongs below.

`texture_id()` lets ImGui show a texture. All of this belongs on one thread.
