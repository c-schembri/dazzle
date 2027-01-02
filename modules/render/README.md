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
- `Scene::decals` paint surfaces, bend them with a normal map, and glow. There may be any number, of which the nearest
  1024 in view show. `MaterialDesc::decals = false` keeps them off a character.
- `Scene::particles` are flat pictures that the program moves.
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
- `Scene::grading` gives a place its own colours: a tint, contrast, saturation, and a table as other programs save them.
  `mix()` goes from one place to another.
- `RendererOptions::measure_detail` finds out how large the textures of each material need to be. `texels()` hands that
  to a [`TextureStreamer`](../streaming/README.md).
- `MeshStreamer` loads finer versions of meshes as the camera comes near, and drops them when memory runs out. Your own
  callback makes them, so they may come from any file.
- Units are metres, y is up, and the front of a triangle is counter-clockwise.

- `MaterialDesc::translucency` lets light from behind through thin things such as leaves. `hair` has two highlights along
  the strand. `Surface::soft` gives both soft edges without sorting: alpha says how many of the pixels show, others in
  each picture, and antialiasing blends them.
- `change()` sets other options while the program runs, such as the size of shadows, occlusion, reflections and rays.
  Meshes and materials stay. `Scene::render_scale` may change with every picture anyway.

## Surfaces of your own

Write one function for how a surface looks, one for where its vertices are, or both. Dazzle does the lighting, shadows
and haze, and runs them alike for depth, all shadows and the picture.

```hlsl
#define SURFACE_VERTEX sway
#define SURFACE_PIXEL leaf
#include <dazzle/render/surface.hlsli>

struct World { float time; float wind; };

void sway(dazzle::VertexPlace place, inout dazzle::SurfaceVertex vertex)
{
  World world = dazzle::scene_constants<World>(place.last);
  vertex.position.x += sin(world.time + place.instance) * world.wind * place.position.y;
}

void leaf(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  surface = dazzle::standard_surface(at);
  surface.color *= at.values.rgb;
}
```

```cmake
dazzle_add_surface(game NAME Leaf SOURCE leaf.hlsl)
```

```cpp
auto shader = renderer->create_surface_shader({.code = *SurfaceCode::load("Leaf"), .reach = 0.5f});
auto material = renderer->create_material({.color_map = leaves, .shader = *shader});
```

- The vertex function runs twice, for this picture and with `place.last` for the one before. Pass that to
  `scene_constants()`, and things that move leave no trail.
- `reach` is how far it moves vertices at most, in metres, so that nothing is left out too early.
- `Scene::constants` reach both functions through `scene_constants<T>()`, `MaterialDesc::constants` through
  `material_constants<T>()`, `MeshDesc::extra` through `mesh_extra<T>()` and `Instance::values` as `values`. Textures and
  buffers are numbers of `ResourceDescriptorHeap`. Name those that passes write in `Scene::uses`.
- `surface.sunlight` is for shadows that you work out yourself.
- `reload()` takes new functions while the program runs. If they fail, the old ones stay.
- Rays see a simple stand-in: the mesh where it is without the function, with the colours and maps of its
  `MaterialDesc`.
- `MeshDesc::generated` needs no vertices at all. The function makes them from `place.vertex`, `place.instance` and
  `place.values`, as for land and water. Give the mesh a ball that holds them. Rays do not see it.

## Many things

An `InstanceSet` stays on the GPU. Resting things cost the processor nothing, however many there are.

```cpp
ModelPart parts[] = {{near_mesh, leaves, 0, 30}, {far_mesh, leaves, 30, 400}};
auto fern = renderer->create_model({.parts = parts});
things.push_back({.transform = transform(place), .values = {1, 0.5f, 0, 0}, .model = fern->index});
auto plants = renderer->create_instance_set({.instances = things});
scene.sets = {&*plants, 1};
```

- The GPU looks at each thing for each view, picks parts by distance, and fades from one to the next.
- `update()` changes single things by their number, and `resize()` shows fewer or more of them.
- Let a compute shader place things by giving the set a `buffer` of `dazzle::SetInstance`, and a `count`.
- Rays do not see sets.
- One view has room for `RendererOptions::set_limit` parts. `RenderStats::lost` counts those that found none.

## Your own passes, water and sky

- `Scene::passes` run before solid surfaces, after them, or over the finished picture. Include
  `<dazzle/render/lighting.hlsli>` there for `light_on()`, which has all lights and shadows, and `through_fog()`.
- After solid surfaces a pass also gets copies of the light and the depth. With `Scene::refraction` blended surfaces have
  them too, as `light_behind()` and `depth_behind()`. That is all that water needs to bend what is below it.
- `place()` says where a mesh lies on the GPU, so that a pass can draw it in a way of its own, such as for a drawing or an
  outline. Read its vertices in the shader as `dazzle::Vertex`.
- A function for the sky includes `<dazzle/render/sky.hlsli>`. `dazzle_add_sky()` compiles it, and `Sky::shader` shows it.
  Every picture works out anew what light it sends and what mirrors show, always in the same time, so the sun may move
  without a hitch. `Fog::sky` gives the haze its colour.

## Light that you can turn on

These cost time for every picture, so they are off until you ask for them. `change()` turns them on and off while the
program runs, which suits a menu with settings.

- `RendererOptions::contact_shadows` lets feet, stones and blades of grass cast shadows right where they touch something.
  They look at the picture alone, so they flicker a little in grass that moves.
- `RendererOptions::volumetric_fog` lets things cast shadows into the haze, which makes shafts of light, and lets lamps
  glow in it. `Scene::fog` still says how dense it is. `Fog::sun_sides` and `Fog::lamps` are for more of each.
- `Scene::probes` lights rooms and caves with what bounces off their walls, without any rays, and keeps the sky out:

```cpp
auto probes = renderer->create_light_probes({
  .transform = dazzle::transform(middle_of_house, {}, {5, 3, 5}), // Half its size from outside.
  .counts = {6, 3, 6},
  .fade = 0.3f, // As thick as its walls.
});
scene.probes = {&*probes, 1};
```

`RendererOptions::probe_rate` of them look around in each picture, the newest near the camera first, so light follows a
lamp or the sun after a while. With 60 probes and one for each picture that is a second. `filled()` says when all have
looked once, such as for a loading screen. With a rate of 0 they keep what they saw. Things that move get their light
but send none on. With the box as large as the house from outside and `fade` as thick as its walls, the rooms get all of
this light and the outside none.

## Several views

```cpp
auto portrait = renderer->create_view({.transparent = true});
renderer->draw(*frame, face, small_picture, *portrait);
renderer->draw(*frame, world, *picture);
```

Each view has its own size, history and statistics. A transparent one has alpha 0 where nothing is, and colours that are
not multiplied by alpha. It shows no clouds. Upscalers and frame generators only work for the picture without a view.

## What it costs

[outdoors.cpp](examples/outdoors/outdoors.cpp) has land without a mesh, 500,000 plants in the wind, up to 90,000 tufts of
grass that a compute shader places, a lake, a character with hair and its portrait. At 2560x1440 on an RX 9070 XT, in
milliseconds of the GPU for both views together, walking along the shore without validation:

| Pass | GPU |
| --- | --- |
| Find in sets, arrange, sort | 0.22 |
| Sun shadows | 0.71 |
| Depth, both times, with its pyramid | 0.57 |
| Ambient occlusion | 1.05 |
| Surfaces, with skin | 1.00 |
| Copies for the water, and the water | 0.24 |
| Sky and its light | 0.17 |
| Antialiasing | 0.25 |
| Bloom and tone mapping | 0.15 |
| From the first pass to the last | 4.9 |

What can be turned on adds this, for the character on the grass and for a small hut from within:

| Option | Grass | Hut |
| --- | --- | --- |
| Contact shadows | 0.39 | 0.04 |
| Volumetric fog | 0.13 | 0.12 |
| Light probes, all at rest | 0.06 | 0.19 |
| Each probe that looks around | | 0.62 |
| Grading | 0.00 | 0.00 |

Both `draw()` calls take between 1 and 2 ms of the processor, no matter whether 0 or 1,000,000 plants rest there.
Looking at them takes the GPU 0.02 to 0.55 ms. `dazzle_outdoors_example --offscreen --frames 1200 --camera walk` prints
the whole list, also with the time of the processor for each pass. `--contact`, `--haze`, `--probes 1` and `--mood` turn
the options on, and `--camera hut` goes inside.

Antialiasing keeps leaves, grass and hair steady. Very fine ones look softer while they move than at rest.

[gallery.cpp](examples/gallery/gallery.cpp) is a smaller program. What is still missing is in
[the status](../../docs/status.md).
