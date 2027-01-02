# Dazzle Development Rules

Dazzle follows the C++ style of [Weave](../weave/AGENTS.md). What matters most, and what differs:

## Goals

- Simple APIs come first. Correctness is not negotiable. Base performance decisions on measurements.
- Stay generic. No type, name or assumption of a particular game.
- Windows and Direct3D 12 only, with Shader Model 6.6 and resource binding tier 3. Everything newer is optional, sits
  behind a field of `Capabilities`, and fails with `Errc::unsupported_feature` where it is missing.
- Use proven libraries for shader compiling, memory allocation, upscaling and storage.

## Errors

- Exceptions are off in our targets through the private `dazzle_no_exceptions`. Never export those flags.
- Functions that can fail return `Result<T>`. Misuse that only a bug can cause uses `require(condition, reason)`.
- A lost device must never crash. Passes record nothing and `submit()` reports it.

## Threads

- Write down for every public function which threads may call it.
- The window's thread only handles messages. Never make it wait for anything else.
- Dazzle starts no threads besides the window's. Background work runs on the `Workers` of the program. DirectStorage
  and the frame generation of FSR start some of their own.
- Passes may be recorded in any order on any thread, and run in the order they were made. Never reorder them.

## Modules

- `core <- window`, `core <- gpu`. The window and GPU modules do not know each other.
- `gpu <- shaders`, `gpu <- render`, `gpu <- compress`, `gpu <- streaming`, `gpu <- latency`,
  `{gpu, render} <- fsr`, `gpu <- imgui`. These are optional.
  `imgui` also takes a `Window` if that module is there.
- Draw many small things with `draw_indexed_batched()`. On an RX 9070 XT an indirect draw that sets a constant takes
  about 0.3 µs, as long as thousands of triangles.
- Files in `modules/render/shaders/include` are for programs, and everything in them is in `namespace dazzle`.
- In a picture with a background, alpha below 0.9 in the light tells antialiasing that a surface is soft, and below 0.5
  that what shows there is brief and must not be averaged away.
- Give shaders `no_index` for a view that does not exist, never another number outside of the descriptor table. An RX
  9070 XT was lost over one, although a branch kept the shader from using it. `no_index` has an empty view. Numbers that
  are not of the table use `no_place`.
- No amplification shaders in the renderer: culling meshlets in one hung an RX 9070 XT, for a reason never found.
- Libraries of card makers plug in through `SwapchainOptions::hooks`, `RendererOptions::upscaler` and
  `RendererOptions::frame_generator`. The gpu and render modules never name one.
- Never let an indirect draw replace only some values of a root parameter: the AMD driver clears the others.
- Texture files store the numbers of `Format`, so add new formats at the end.
- Add every new public header to `modules/core/umbrella/dazzle`, unless another header there includes it.
- Each module lives in `modules/<name>/` with its headers, sources, tests and examples.
- Public headers contain no Windows or Direct3D types, and never include `<chrono>`, `<format>`, `<filesystem>`,
  `<functional>`, `<algorithm>` or stream headers. Native objects are available as `void *`.

## Tests

- GPU tests run with validation on real hardware and again on WARP. Any message of the debug layer fails them.
- Run CTest in Debug and Release. Tests use hidden windows and never take the keyboard.
- A failed `REQUIRE` does not stop a test, because exceptions are off. Return before using a failed Result.
- `dazzle_render_scene_tests` compares whole pictures with stored ones. After a wanted change, run it with
  `DAZZLE_TEST_SOFTWARE=1 DAZZLE_UPDATE_PICTURES=1` and look at the new pictures before committing them.
- Set `DAZZLE_TEST_SECONDS` to let its stress test run for longer than 4 seconds.
- Say honestly which hardware something was tested on.

## Style

- Use the checked-in `.clang-format`. Always use braces. Blank lines between definitions.
- `///` comments on public types and functions say what they do, then threads, failure and ownership.
- Short, plain docs for people. Update the existing guide instead of adding another.
