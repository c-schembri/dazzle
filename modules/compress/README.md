# Compressed textures

`compress()` turns a picture from `load_image()` into BC1, BC3, BC4, BC5 or BC7 blocks with all smaller levels.
`create_texture()` uploads them. Textures then take a quarter to an eighth of the memory, and GPUs read them faster.

```cpp
auto image = load_image("wall.png");
auto blocks = compress(*image, {.workers = threads.workers()});
auto texture = create_texture(device, *blocks, "Wall");
```

BC7 takes time, so compress when building a game and not when starting it. The blocks come from
[bc7enc](https://github.com/richgel999/bc7enc_rdo). HDR pictures (BC6H) are not supported.
