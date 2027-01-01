# What is done and what is not

Tested on an AMD Radeon RX 9070 XT and on WARP, both with validation. Nothing has run on Nvidia or Intel cards yet.

| Area | Done | Missing |
| --- | --- | --- |
| Window | Own thread, DPI, displays, borderless, raw mouse, text, input methods, clipboard, drops, XInput with rumble, DualShock 4 and DualSense (never tried with a real one) | Other controllers |
| Device | Card choice, capabilities, Agility SDK, validation, crash reports, loss | |
| Resources | All texture kinds, bindless, uploads, readback, temporary memory, budgets, sparse textures, sampler feedback, eviction by hand or by use, block compression | Compressing HDR pictures |
| Streaming | Reading files with DirectStorage and unpacking them on the GPU, textures and versions of meshes within a budget, measuring how much detail materials need | |
| Passes | Graphics, compute, async compute, copies, parallel recording, indirect, mesh shaders, shading rate, ray tracing, work graphs | Frame generation |
| Shaders | Build step, variants, background pipelines, disk cache, replacing pipelines, compiling at run time, reflection, watching files | |
| Display | VSync, tearing, latency, HDR, frame limiter | |
| Tools | Timings, screenshots, markers, ImGui | |
| Rendering | Materials, sun with cascaded shadows, 1024 clustered lights, shadow maps for lamps and spotlights, simple sky or an environment picture that lights surfaces, reflections of what the picture shows and, with rays, of the rest, ray-traced bounced light, culling by view and by what hides behind other things, levels of detail, meshlets that compute shaders cull, cutouts, blending, motion vectors, temporal antialiasing, ambient occlusion, bloom, automatic exposure, skeletons, morph targets, height fog, decals, particles that the program moves and emitters that the GPU moves, clouds, dynamic resolution with temporal upscaling, a hook for upscalers from card makers (never tried with a real one), tone mapping, HDR output (numbers tested, never seen on an HDR display) | Skeletons and holes of cutouts in what rays find, clouds that cast shadows or can be flown through |
| Project | Tests in Debug and Release, stored pictures to compare with, a stress test of all threads, installing, `find_package`, a CI workflow | The workflow has never run, because the repository is not on GitHub |
