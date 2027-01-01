# Dazzle

Windows, input and Direct3D 12 rendering for games, in C++23. Dazzle knows nothing about your game: no entities and no
file formats. An optional renderer draws lists of meshes and lights.

- A window has its own thread, so dragging it or a slow frame never holds up input.
- Passes say what they read and write. Dazzle works out the synchronization, also between graphics and async compute.
- Any thread may record passes. They reach the GPU in the order you wrote them.
- Every texture and buffer has an index that all shaders can use.
- Uploads and pipelines happen in the background.
- Errors are values. Nothing throws.

It needs 64-bit Windows 10 or 11 and a graphics card with Shader Model 6.6: from 2015 on for AMD and Nvidia, and 2020
on for Intel. `Device::create()` says so when a card is too old.

## Use it

```cmake
add_subdirectory(dazzle)
target_link_libraries(game PRIVATE dazzle::window dazzle::gpu)
dazzle_add_shaders(game SOURCE game.hlsl ENTRIES GameVS GamePS)
dazzle_deploy(game DEBUG_LAYER Debug)
```

`dazzle_deploy()` puts the Direct3D runtime beside the program. Ask for the rest only if you use it: `DEBUG_LAYER` for
`DeviceOptions::validation`, `COMPILER` for compiling shaders at run time, `WARP` for the software renderer and `FSR`.
Name configurations after the first two, as above, to keep them out of a release.

To download one fixed version instead of keeping a copy, and only the modules you want:

```cmake
include(FetchContent)
set(DAZZLE_MODULES gpu imgui)
FetchContent_Declare(dazzle URL https://github.com/c-schembri/dazzle/archive/<commit>.tar.gz)
FetchContent_MakeAvailable(dazzle)
```

Or install it with `cmake --install build/windows --config Release --prefix <folder>`, and write
`find_package(dazzle REQUIRED COMPONENTS window gpu)` instead of the first line. Install Debug into the same folder too if
you build both.

`#include <dazzle>` brings in every module that the program links.

```cpp
auto window = dazzle::Window::create({.title = "Game"});
auto device = dazzle::Device::create({.validation = true});
auto swapchain = dazzle::Swapchain::create(*device, window->native_handle());

auto frame = device->begin_frame();
auto picture = frame->acquire(*swapchain);
{
  auto pass = frame->render({.name = "Scene", .colors = {{.texture = *picture}}});
  pass.bind(pipeline);
  pass.draw(3);
}
device->submit(std::move(*frame));
```

Real code checks each `Result`. [parallel.cpp](modules/gpu/examples/parallel/parallel.cpp) is a complete program that
simulates and draws on different threads.

## Build

```
cmake --preset windows
cmake --build --preset debug
ctest --preset debug
```

Visual Studio 2022 is all you need. CMake downloads the Direct3D runtime, the shader compiler and the other libraries.

## More

- [Frames, passes and resources](modules/gpu/README.md)
- [Windows and input](modules/window/README.md)
- [Drawing a scene](modules/render/README.md)
- [Shaders at run time](modules/shaders/README.md)
- [Compressed textures](modules/compress/README.md)
- [Loading worlds that do not fit](modules/streaming/README.md)
- [AMD FSR: upscaling and pictures in between](modules/fsr/README.md)
- [Less delay with Anti-Lag 2 and Reflex](modules/latency/README.md)
- [Dear ImGui](modules/imgui/README.md)
- [Threads](docs/threads.md)
- [What is done and what is not](docs/status.md)
- [Development rules](AGENTS.md)
