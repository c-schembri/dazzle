# What is done and what is not

Tested on an AMD Radeon RX 9070 XT and on WARP, both with validation. Nothing has run on Nvidia or Intel cards yet.

| Area | Done | Missing |
| --- | --- | --- |
| Window | Own thread, DPI, displays, borderless, raw mouse, text, input methods, clipboard, drops, XInput, rumble | Controllers without XInput |
| Device | Card choice, capabilities, Agility SDK, validation, crash reports, loss | |
| Resources | All texture kinds, bindless, uploads, readback, temporary memory, budgets | Eviction, sparse textures |
| Passes | Graphics, compute, async compute, copies, parallel recording, indirect, mesh shaders, shading rate | Ray tracing |
| Shaders | Build step, variants, background pipelines, disk cache, replacing pipelines | Compiling at run time, reflection |
| Display | VSync, tearing, latency, HDR | Frame limiter |
| Tools | Timings, screenshots, markers | ImGui |
