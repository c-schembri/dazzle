# Loading worlds that do not fit

Three things, each of which works alone:

| | |
| --- | --- |
| `Storage` | Reads files straight into buffers and textures with DirectStorage, and lets the GPU unpack them |
| `TextureStreamer` | Keeps the levels of many textures in video memory that the picture needs, within a budget |
| `MeshStreamer` | The same for versions of meshes. It is in the [render module](../render/README.md) |

## Textures

Write each texture once, when you build the program's data. `compress()` of the compress module makes the levels.

```cpp
write_texture("rock.dztx", {.format = Format::bc7_srgb, .width = 4096, .height = 4096, .levels = levels});
```

Then open as many of them as you like. Only the smallest levels are loaded at first, so there is always something to draw.

```cpp
auto textures = TextureStreamer::create(*device, {.budget = 2ull << 30});
auto rock = textures->open("rock.dztx");
auto renderer = Renderer::create(*device, {.measure_detail = true});
auto material = renderer->create_material({.color_map = *rock});

// For each frame, before it is drawn:
textures->want(*rock, renderer->texels(*material));
textures->update();
```

The renderer measures on the GPU how many texels each material could show. Materials follow their textures by themselves.
Shaders of your own ask for `device->sampled(*rock)` again in every frame, because the index changes with what is there.

A renderer's material may use several textures: want the same number for each. A texture in several materials wants the
largest number, so just call `want()` for each material.

## Files

`Storage` is for other large data. `squeeze()` packs it, and `read()` unpacks it on the way.

Damaged data that the GPU unpacks can make it stop responding, and DirectStorage does not check it. Turn `unpack_on_gpu`
off for files that other people may have changed. Texture files carry checksums for their description and for everything
that the CPU reads, but not for levels that go straight to the GPU.

DirectStorage needs `dstorage.dll` and `dstoragecore.dll` next to the program. `dazzle_deploy()` copies them.
