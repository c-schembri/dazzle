# AMD FSR

`FsrUpscaler` makes large pictures of small ones, and `FsrFrameGenerator` shows one more picture between every two that
were drawn. Both plug into the [renderer](../render/README.md).

```cpp
auto upscaler = FsrUpscaler::create(*device);
auto generator = FsrFrameGenerator::create(*device);

auto swapchain = Swapchain::create(
  *device, window->native_handle(), {.vsync = false, .hooks = {generator->present_hook(), latency.hook()}});
auto renderer = Renderer::create(*device, {
  .target = swapchain->format(),
  .upscaler = upscaler->hook(),
  .frame_generator = generator->hook(),
});

// In each Scene, draw half of the width and height:
scene.render_scale = 0.5f;
```

[fans.cpp](examples/fans/fans.cpp) is a complete program.

- Both fail with `Errc::unsupported_feature` where something is missing. Draw without them then.
- They outlive the renderer and the swap chain, and go before the device.
- FSR picks its version by the card: an RX 9070 XT gets FSR 4, and WARP FSR 3.
- Motion vectors matter: set `Instance::last_transform` for what moves, and `Scene::cut` when the camera jumps.
- Draw menus and text into a texture of their own and give it to `set_overlay()`. In the picture they would smear.
- Frame generation makes motion smoother, not input faster. Have at least 60 drawn pictures in a second, and use a
  [`LatencyReducer`](../latency/README.md).
- The libraries of AMD start two threads for frame generation.

## Files

`dazzle_deploy(<target> FSR)` copies three libraries of AMD next to the program, 87 MB together. They are signed by AMD
and come under [its own license](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/license.md),
which the installed package has in `share/dazzle/licenses`.

## Other libraries

DLSS and XeSS fit into the same places: `RendererOptions::upscaler`, `RendererOptions::frame_generator` and
`SwapchainOptions::hooks`. Dazzle brings neither.
