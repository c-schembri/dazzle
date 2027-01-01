# Drawing a scene

`Renderer` draws meshes with physically based materials on top of the GPU module. Use it as it is, or write passes of
your own instead: nothing else in Dazzle depends on it.

```cpp
auto renderer = Renderer::create(*device, {.target = swapchain->format()});
auto mesh = renderer->create_mesh({.vertices = vertices, .indices = indices});
auto material = renderer->create_material({.color = {1, 0.5f, 0.2f, 1}, .roughness = 0.3f});

Instance instances[] = {{*mesh, *material, transform({0, 1, -5})}};
renderer->draw(*frame, {.camera = camera, .instances = instances}, *picture);
```

A `Scene` holds everything for one picture, and the renderer keeps no part of it. One thread can therefore fill the next
scene, for example from a physics step, while another draws this one.

- The GPU skips instances outside the view or hidden behind others, and picks a level of detail for the rest. It looks
  twice, so nothing is ever missing from a picture.
- It also skips parts of larger meshes. `create_mesh()` sorts their triangles for that, which takes about a sixth of a
  second for a million of them, so call it on a background thread. `MeshDesc::keep_order` prevents it.
- The sun has four shadow maps, which cover up to `Sun::shadow_distance`.
- Up to 1024 lights may shine at once. Those with `Light::shadows` share `RendererOptions::light_shadows` maps.
- Blended surfaces are sorted by the centre of their instance, cast no shadow and always use the finest level.
- Edges are smoothed over several pictures. Set `Instance::last_transform` for what moves, and `Scene::cut` when the
  camera jumps, or old pictures shine through.
- Give `MeshDesc` a skin or morph targets, and each `Instance` its joints and weights. Joints come as the joint now times
  the inverse of the joint in the pose that the mesh was made in.
- For HDR, set `RendererOptions::target` and `color_space` to those of the swap chain.
- `Scene::decals` paint surfaces, and `Scene::particles` are flat pictures that the program moves.
- `Scene::render_scale` draws fewer pixels and lets antialiasing fill in the rest. `ResolutionScaler` picks it from the time
  that the GPU took.
- `RendererOptions::upscaler` and `frame_generator` hand pictures to another library. Dazzle brings
  [FSR](../fsr/README.md), and DLSS or XeSS fit in the same way.
- `create_environment()` takes an HDR picture of the whole world. Put it into `Sky::environment` to show it and light the
  scene with it. Loading picture files is up to the program.
- Smooth surfaces mirror what the last picture showed. That needs antialiasing, and things outside the picture are
  missing.
- `Scene::emitters` are fountains, fires and smoke that the GPU moves. They keep nothing between pictures: the time alone
  says where each particle is.
- `Scene::clouds` fills a layer of the sky with clouds that the sun lights, and that cast shadows on what is below them.
  The camera can fly through them and above them.
- `MaterialDesc::height_map` carves bricks and cobbles into flat surfaces. This is parallax occlusion mapping: the picture
  shifts as if it were deep, but the outline of things stays flat.
- `MaterialDesc::clear_coat` is for car paint and varnish, `sheen` for cloth and velvet, and `scatter_distance` for skin,
  wax and marble, where light spreads below the surface.
- `RendererOptions::ray_traced_reflections` mirrors what the picture does not show, such as things behind the camera.
- `RendererOptions::ray_traced_light` lets light bounce from surface to surface. It averages over about 30 pictures, so a
  lamp that goes out fades within half a second.
- Rays see skeletons, morph targets, the holes of cutouts and up to four blended surfaces in a row, but no particles and
  no clouds. They need the shape of every posed instance anew for each picture, so crowds cost time.
- Ambient occlusion, bloom and automatic exposure are options of the renderer.
- `RendererOptions::measure_detail` finds out how large the textures of each material need to be. `texels()` hands that
  to a [`TextureStreamer`](../streaming/README.md).
- `MeshStreamer` loads finer versions of meshes as the camera comes near, and drops them when memory runs out. Your own
  callback makes them, so they may come from any file.
- Units are metres, y is up, and the front of a triangle is counter-clockwise.

[gallery.cpp](examples/gallery/gallery.cpp) is a complete program. What is still missing is in
[the status](../../docs/status.md).
