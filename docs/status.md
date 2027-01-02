# What is done and what is not

Tested on an AMD Radeon RX 9070 XT and on WARP, both with validation. Nothing has run on Nvidia or Intel cards yet.

| Area | Done | Missing |
| --- | --- | --- |
| Window | Own thread, DPI, displays, borderless, raw mouse, text, input methods, clipboard, drops, XInput with rumble, DualShock 4, DualSense and some 800 others with mappings of SDL (never tried with a real one) | Rumble for all but XInput, controllers that need a greeting first |
| Device | Card choice, capabilities, Agility SDK, validation, crash reports, loss | |
| Resources | All texture kinds, bindless, uploads, readback, temporary memory, budgets, sparse textures, sampler feedback, eviction by hand or by use, block compression, also of HDR pictures | |
| Streaming | Reading files with DirectStorage and unpacking them on the GPU, textures and versions of meshes within a budget, measuring how much detail materials need | |
| Passes | Graphics, compute, async compute, copies, parallel recording, indirect, mesh shaders, shading rate, ray tracing, work graphs | |
| Shaders | Build step, variants, background pipelines, disk cache, replacing pipelines, compiling at run time, reflection, watching files | |
| Display | VSync, tearing, latency, HDR, frame limiter | |
| Libraries of card makers | FSR upscaling (4.1.2 on the card, 3.1.6 on WARP), FSR frame generation (4.0.2 and 3.1.6), Anti-Lag 2, and Reflex, which has never run | DLSS, XeSS and XeLL, for which there are only hooks. Nobody measured how much delay Anti-Lag 2 saves, or judged generated pictures by eye |
| Tools | Timings, screenshots, markers, ImGui in a `Window` or any `HWND` | |
| Rendering | Materials, height maps with parallax occlusion, sun with cascaded shadows, 1024 clustered lights, shadow maps for lamps and spotlights, simple sky or an environment picture that lights surfaces, reflections of what the picture shows and, with rays, of the rest, ray-traced bounced light, rays that see skeletons, morph targets, holes of cutouts and blended surfaces, clear coats, cloth, skin that scatters light, culling by view and by what hides behind other things, levels of detail, meshlets that compute shaders cull, cutouts, blending, motion vectors, temporal antialiasing, ambient occlusion, bloom, automatic exposure, skeletons, morph targets, height fog, haze with shafts of light, contact shadows, light probes, decals that bend surfaces and glow, colour grading, particles that the program moves and emitters that the GPU moves, clouds to fly through that cast shadows, dynamic resolution with temporal upscaling, hooks for upscalers and frame generators, tone mapping, HDR output (numbers tested, never seen on an HDR display), surfaces, sky and passes of the program, instance sets that stay on the GPU, meshes without vertices, refraction, thin leaves, hair, soft edges, several views with transparent backgrounds, other options while running | Particles, clouds, instance sets and meshes without vertices in what rays find, and metal, coats, cloth and skin there, which look painted |
| Project | Tests in Debug and Release, stored pictures to compare with, a stress test of all threads, installing, `find_package`, use as a downloaded folder, a CI workflow that tests on WARP | |
