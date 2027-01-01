# Windows and input

```cpp
auto window = dazzle::Window::create({.title = "Game", .width = 1280, .height = 720});
dazzle::InputState input;

input.begin_frame();
for (auto &event : window->take_events()) {
  input.add(event);
}
if (input.pressed(dazzle::Key::escape)) { ... }
```

- Events arrive in order with their time. Presses are never lost, even when a frame takes a second.
- `Key` names a place on the keyboard. `key_name()` gives the letter that is printed there.
- `capture_mouse(true)` hides the pointer and sends raw `mouse_delta` events. Losing the focus pauses it.
- `text` events hold what was typed. Call `begin_text_input()` while a text field is active, so that input methods for
  Chinese, Japanese and Korean work.
- Sizes in `WindowOptions` grow with the scale of the display. Sizes in events and `width()` are pixels.
- `set_mode(WindowMode::borderless)` covers the display. There is no exclusive fullscreen, which Windows no longer needs.
- `read_gamepad()` supports controllers that speak XInput, and others without rumble: DualShock 4, DualSense and some 800
  more from the [list that SDL games use](https://github.com/mdqinc/SDL_GameControllerDB). `add_gamepad_mappings()` takes
  more lines in its format. All of these are tested with made-up data, but nobody has tried a real one yet.
- Some controllers only send reports after a greeting, which Dazzle does not know. A Switch Pro by cable is probably one.

`FrameLimiter` in `dazzle/limiter.hpp` holds a loop to a steady rate, for example to save power in menus.
