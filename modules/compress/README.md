# Compressed textures

`compress()` turns a picture from `load_image()` into BC1, BC3, BC4, BC5 or BC7 blocks with all smaller levels.
`create_texture()` uploads them. Textures then take a quarter to an eighth of the memory, and GPUs read them faster.

```cpp
auto image = load_image("wall.png");
auto blocks = compress(*image, {.workers = threads.workers()});
auto texture = create_texture(device, *blocks, "Wall");
```

HDR pictures, such as skies and lamps, go into BC6H:

```cpp
HdrImage light{.width = 1024, .height = 512, .pixels = floats};
auto blocks = compress(light, {.workers = threads.workers()});
```

BC7 and above all BC6H take time, so compress when building a game and not when starting it. One thread needs about half
a minute for a million pixels of BC6H. The blocks come from
[bc7enc](https://github.com/richgel999/bc7enc_rdo), and those for BC6H from
[DirectXTex](https://github.com/microsoft/DirectXTex).
