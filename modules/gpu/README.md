# Frames, passes and resources

## Passes say what they use

```cpp
{
  auto pass = frame.compute({
    .name = "Light",
    .uses = {{depth, Access::sampled}, {light, Access::storage}},
    .async = true,
  });
  pass.bind(light_pipeline);
  pass.constants(Constants{device.sampled(depth), device.storage(light)});
  pass.dispatch(width / 8, height / 8);
}
```

The `uses` are all that Dazzle needs to synchronize passes, on one queue or two. Render targets name themselves.
Textures and buffers that were only filled by `Device::upload()`, and that no pass ever writes, need no mention.

A pass ends when it goes out of scope, which must happen before `Device::submit()`.

## Shaders find everything by index

```hlsl
#include <dazzle/bindings.hlsli>

struct Constants {
  uint depth;
  uint light;
};

ConstantBuffer<Constants> constants : register(b0);

Texture2D<float> depth = ResourceDescriptorHeap[constants.depth];
float value = depth.SampleLevel(linear_clamp, place, 0);
```

`Device::sampled()` and `Device::storage()` give the indices. `b0` holds up to 128 bytes of `constants()`, and `b1` and
`b2` hold `uniforms()`. Use `NonUniformResourceIndex` when neighbouring pixels may use different indices.

`dazzle_add_shaders()` compiles them with the program. The end of each name tells the stage: `VS`, `PS`, `CS`, `MS`, `AS`, or `RT` for a library of
ray tracing or work graph shaders.

## Recording on many threads

```cpp
auto pieces = frame.render_parallel(description, 8);
dazzle::parallel_for(workers, 8, [&](u32 i) {
  auto pass = std::move(pieces[i]);
  draw_part(pass, i);
});
```

## Memory

- `Frame::allocate()`, `uniforms()` and `structured()` are for data that changes every frame.
- `Frame::temporary()` is for targets that only one frame needs. They take turns in the same memory.
- `Device::upload()` fills new textures and buffers in the background. Frames wait for it on the GPU only.
- `Device::destroy()` is always safe. The object stays until the GPU has finished with it.

## Textures larger than memory

Create a texture with `sparse`, and give only the tiles that are needed memory with `Device::map_tiles()` before
`upload()`. Shaders read zero elsewhere, and `CheckAccessFullyMapped()` tells them. `create_feedback()` records which
levels shaders wanted, and `CopyPass::read_feedback()` turns that into numbers.

## Rays

```cpp
frame.build(std::span(&mesh, 1));
frame.build(scene, instances);
auto pass = frame.compute({.name = "Rays", .uses = {{device.buffer(scene), Access::rays}, {light, Access::storage}}});
```

Any shader can then ask `RaytracingAccelerationStructure scene = ResourceDescriptorHeap[index]` with a `RayQuery`. The
index comes from `Device::sampled(scene)`. `create_ray_pipeline()` and `ComputePass::trace()` are for shaders per hit.
Build a mesh once, or `update()` it when its vertices move. Build the scene whenever anything moved.

For meshes that stay, set `compactable` and call `Frame::compact()` before building the scene. A few frames after the
build it moves them into less memory. A geometry may also hold boxes for shapes that a shader finds by itself.
With a `RayQuery`, commit such a hit only if it is nearer than `CommittedRayT()`. Some cards do not check, and then a
farther shape wins.

Rays, sparse textures, feedback and work graphs depend on the card. Look at `Device::capabilities()` first.

## Finding mistakes

- `DeviceOptions::validation` checks every call and logs mistakes.
- Names of passes and resources show up in PIX and RenderDoc.
- After a lost device the log says which pass was running.
- `Device::timings()` has the GPU and CPU time of every pass.

Depth is reversed by default: 1 is near and 0 is far, which keeps the most precision.
