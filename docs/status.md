# What is done and what is not

Tested on an AMD Radeon RX 9070 XT and on WARP, both with validation. Nothing has run on Nvidia or Intel cards yet.

| Area | Done | Missing |
| --- | --- | --- |
| Window | Own thread, DPI, displays, borderless, raw mouse, text, input methods, clipboard, drops, XInput, rumble | Controllers without XInput |
| Device | Card choice, capabilities, Agility SDK, validation, crash reports, loss | |
| Resources | All texture kinds, bindless, uploads, readback, temporary memory, budgets, sparse textures, sampler feedback, eviction by hand | Automatic eviction, DirectStorage, block compression |
| Passes | Graphics, compute, async compute, copies, parallel recording, indirect, mesh shaders, shading rate, ray tracing, work graphs | Compacting ray meshes, rays against boxes, upscalers and frame generation. Shading rate has no test |
| Shaders | Build step, variants, background pipelines, disk cache, replacing pipelines, compiling at run time, reflection, watching files | |
| Display | VSync, tearing, latency, HDR | Frame limiter |
| Tools | Timings, screenshots, markers, ImGui | |
| Rendering | | Everything above passes: materials, lights, shadows, sky, antialiasing, culling, animation |
| Project | Tests in Debug and Release | CI, installing, `find_package` |
