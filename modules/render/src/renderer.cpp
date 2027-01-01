#include "ranges.hpp"
#include "view.hpp"
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/render.hpp>
#include <ClustersCS.h>
#include <CullCS.h>
#include <CutoutPS.h>
#include <ScreenVS.h>
#include <SkyPS.h>
#include <SurfacePS.h>
#include <SurfaceVS.h>
#include <ToneMapPS.h>
#include <algorithm>

namespace dazzle {

namespace {

using namespace detail;

constexpr Format light_format = Format::rgba16_float;
constexpr Format depth_format = Format::d32_float;
/// The camera and the cascades of the sun, each with instances that show one side and instances that show both.
constexpr u32 view_count = 1 + cascade_count;
constexpr u32 count_bytes = view_count * 2 * sizeof(u32);
/// No device prepares more frames ahead than this.
constexpr u64 frame_delay = 4;

struct MeshObject {
  GpuMesh gpu;
  u32 vertices = 0;
  u32 first_index = 0;
  u32 indices = 0;
};

struct MaterialObject {
  GpuMaterial gpu;
  Surface surface = Surface::solid;
};

struct OldMesh {
  MeshObject mesh;
  u64 frame = 0;
};

struct Pipelines {
  Pipeline cull;
  Pipeline clusters;
  Pipeline sky;
  Pipeline tone_map;
  Pipeline blended;
  Pipeline blended_two_sided;
  /// One-sided, then two-sided.
  std::array<Pipeline, 2> depth;
  std::array<Pipeline, 2> shadow;
  std::array<Pipeline, 2> surface;
};

template <std::size_t N>
Shader embedded(const unsigned char (&code)[N])
{
  return Shader(std::span<const u8>(code));
}

/// Positions within the draws of one view.
struct Buckets {
  u32 first = 0;
  u32 one_sided = 0;
  u32 two_sided = 0;
};

} // namespace

struct Renderer::Impl {
  Device &device;
  RendererOptions options;
  Pipelines pipelines;
  Buffer vertices;
  Buffer indices;
  Buffer arguments;
  u32 argument_limit = 0;
  Buffer counts;
  Buffer clusters;
  Texture shadow_map;

  /// Guards everything below.
  std::mutex mutex;
  Ranges vertex_ranges;
  Ranges index_ranges;
  Pool<MeshObject, MeshTag> meshes;
  Pool<MaterialObject, MaterialTag> materials;
  std::vector<OldMesh> old_meshes;
  u64 frame_number = 0;

  struct Counted {
    Readback readback;
    u32 instances = 0;
  };

  std::vector<Counted> counted;
  RenderStats stats;

  Impl(Device &device, const RendererOptions &options)
      : device(device), options(options), vertex_ranges(options.vertex_limit), index_ranges(options.index_limit)
  {
  }

  ~Impl();
  Result<void> open();
  Result<void> make_pipelines();
  Result<void> reserve_arguments(u32 count);
  void collect_meshes();
  void read_counts();
  GpuMaterial gpu_material(const MaterialDesc &desc) const;
  void draw_instances(
    RenderPass &pass,
    const std::array<Pipeline, 2> &pipelines,
    u32 view,
    const Buckets &buckets,
    u64 frame_data);
};

Renderer::Impl::~Impl()
{
  for (auto buffer : {vertices, indices, arguments, counts, clusters}) {
    device.destroy(buffer);
  }
  device.destroy(shadow_map);
  auto &p = pipelines;
  for (auto pipeline : {p.cull, p.clusters, p.sky, p.tone_map, p.blended, p.blended_two_sided}) {
    device.destroy(pipeline);
  }
  for (auto &pair : {p.depth, p.shadow, p.surface}) {
    device.destroy(pair[0]);
    device.destroy(pair[1]);
  }
}

Result<void> Renderer::Impl::make_pipelines()
{
  Result<void> result;
  auto keep = [&](const Result<Pipeline> &made) {
    if (!made) {
      result = fail(made.error());
    }
    return made.value_or(Pipeline{});
  };
  pipelines.cull = keep(device.create_pipeline(ComputePipelineDesc{embedded(CullCS), "Cull"}));
  pipelines.clusters = keep(device.create_pipeline(ComputePipelineDesc{embedded(ClustersCS), "Light clusters"}));
  GraphicsPipelineDesc screen{.vertex = embedded(ScreenVS), .cull = Cull::none};
  auto sky = screen;
  sky.pixel = embedded(SkyPS);
  sky.colors = {{light_format}};
  sky.depth = depth_format;
  sky.depth_write = false;
  sky.name = "Sky";
  pipelines.sky = keep(device.create_pipeline(sky));
  auto tone = screen;
  tone.pixel = embedded(ToneMapPS);
  tone.colors = {{options.target}};
  tone.name = "Tone map";
  pipelines.tone_map = keep(device.create_pipeline(tone));
  for (u32 both : {0u, 1u}) {
    GraphicsPipelineDesc depth{.vertex = embedded(SurfaceVS), .depth = depth_format};
    depth.cull = both ? Cull::none : Cull::back;
    auto surface = depth;
    if (both) {
      depth.pixel = embedded(CutoutPS);
    }
    depth.name = "Depth";
    pipelines.depth[both] = keep(device.create_pipeline(depth));
    auto shadow = depth;
    shadow.depth_clip = false;
    shadow.name = "Shadow";
    pipelines.shadow[both] = keep(device.create_pipeline(shadow));
    surface.pixel = embedded(SurfacePS);
    surface.colors = {{light_format}};
    surface.depth_write = false;
    // Whatever shows was already found, including the holes of cutouts.
    surface.depth_compare = Compare::equal;
    surface.name = "Surface";
    pipelines.surface[both] = keep(device.create_pipeline(surface));
    surface.colors = {{light_format, Blend::alpha}};
    surface.depth_compare = Compare::greater_equal;
    surface.name = "Blended surface";
    (both ? pipelines.blended_two_sided : pipelines.blended) = keep(device.create_pipeline(surface));
  }
  return result;
}

Result<void> Renderer::Impl::open()
{
  if (auto made = make_pipelines(); !made) {
    return made;
  }
  Result<void> result;
  auto keep = [&]<class T>(const Result<T> &made) {
    if (!made) {
      result = fail(made.error());
    }
    return made.value_or(T{});
  };
  vertices = keep(device.create_buffer(
    {.size = u64{options.vertex_limit} * sizeof(Vertex), .stride = sizeof(Vertex), .name = "Vertices"}));
  indices = keep(device.create_buffer({.size = u64{options.index_limit} * 4, .name = "Indices"}));
  counts = keep(device.create_buffer({.size = count_bytes, .stride = 4, .storage = true, .name = "Draw counts"}));
  constexpr u32 cluster_count = cluster_grid[0] * cluster_grid[1] * cluster_grid[2];
  clusters = keep(device.create_buffer(
    {.size = cluster_count * light_words * 4, .stride = 4, .storage = true, .name = "Light clusters"}));
  shadow_map = keep(device.create_texture({
    .format = depth_format,
    .width = options.shadow_size,
    .height = options.shadow_size,
    .layers = cascade_count,
    .name = "Sun shadows",
  }));
  return result;
}

Result<void> Renderer::Impl::reserve_arguments(u32 count)
{
  if (count <= argument_limit) {
    return {};
  }
  auto limit = std::max({count, argument_limit * 2, 1024u});
  auto made = device.create_buffer({
    .size = u64{limit} * sizeof(DrawIndexedArguments),
    .stride = sizeof(DrawIndexedArguments),
    .storage = true,
    .name = "Draws",
  });
  if (!made) {
    return fail(made.error());
  }
  device.destroy(arguments);
  arguments = *made;
  argument_limit = limit;
  return {};
}

void Renderer::Impl::collect_meshes()
{
  std::erase_if(old_meshes, [&](const OldMesh &old) {
    if (old.frame + frame_delay >= frame_number) {
      return false;
    }
    vertex_ranges.give(old.mesh.gpu.first_vertex, old.mesh.vertices);
    index_ranges.give(old.mesh.first_index, old.mesh.indices);
    return true;
  });
}

void Renderer::Impl::read_counts()
{
  std::erase_if(counted, [&](const Counted &entry) {
    auto bytes = device.read(entry.readback);
    if (!bytes) {
      return false;
    }
    u32 values[view_count * 2]{};
    std::memcpy(values, bytes->data(), std::min(bytes->size(), sizeof(values)));
    stats = {.instances = entry.instances, .visible = values[0] + values[1]};
    for (u32 i = 2; i < view_count * 2; ++i) {
      stats.shadow_draws += values[i];
    }
    return true;
  });
}

GpuMaterial Renderer::Impl::gpu_material(const MaterialDesc &desc) const
{
  auto index = [&](Texture texture) {
    return texture ? device.sampled(texture) : no_index;
  };
  GpuMaterial out{
    .color = desc.color,
    .emission = desc.emission,
    .roughness = desc.roughness,
    .metalness = desc.metalness,
    .cutoff = desc.cutoff,
    .color_map = index(desc.color_map),
    .surface_map = index(desc.surface_map),
    .normal_map = index(desc.normal_map),
    .emission_map = index(desc.emission_map),
  };
  if (desc.surface == Surface::cutout) {
    out.flags |= cutout_flag;
  }
  if (desc.two_sided) {
    out.flags |= two_sided_flag;
  }
  return out;
}

void Renderer::Impl::draw_instances(
  RenderPass &pass,
  const std::array<Pipeline, 2> &kinds,
  u32 view,
  const Buckets &buckets,
  u64 frame_data)
{
  pass.uniforms(1, frame_data);
  pass.constants(view);
  pass.indices(indices);
  constexpr u64 stride = sizeof(DrawIndexedArguments);
  auto first = buckets.first * stride;
  auto count = view * 2 * u64{sizeof(u32)};
  if (buckets.one_sided && pass.bind(kinds[0])) {
    pass.draw_indexed_indirect(arguments, first, buckets.one_sided, counts, count);
  }
  if (buckets.two_sided && pass.bind(kinds[1])) {
    first += buckets.one_sided * stride;
    pass.draw_indexed_indirect(arguments, first, buckets.two_sided, counts, count + sizeof(u32));
  }
}

Result<Renderer> Renderer::create(Device &device, const RendererOptions &options)
{
  if (!options.vertex_limit || !options.index_limit || !options.shadow_size || options.level_error <= 0) {
    return fail(Errc::invalid_argument);
  }
  auto impl = std::make_unique<Impl>(device, options);
  if (auto opened = impl->open(); !opened) {
    return fail(opened.error());
  }
  return Renderer(std::move(impl));
}

Renderer::Renderer(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

Renderer::~Renderer() = default;
Renderer::Renderer(Renderer &&) noexcept = default;
Renderer &Renderer::operator=(Renderer &&) noexcept = default;

Result<Mesh> Renderer::create_mesh(const MeshDesc &desc)
{
  auto &impl = *impl_;
  auto levels = desc.levels;
  auto index_count = static_cast<u32>(desc.indices.size());
  if (levels.empty()) {
    levels = {{.index_count = index_count}};
  }
  bool valid = !desc.vertices.empty() && !desc.indices.empty() && levels.size() <= level_limit &&
    std::ranges::all_of(
      levels,
      [&](const MeshLevel &level) {
        return level.index_count && level.index_count % 3 == 0 && level.first_index <= index_count &&
          level.index_count <= index_count - level.first_index;
      }) &&
    std::ranges::all_of(desc.indices, [&](u32 index) {
      return index < desc.vertices.size();
    });
  if (!valid) {
    return fail(Errc::invalid_argument);
  }

  MeshObject mesh{.vertices = static_cast<u32>(desc.vertices.size()), .indices = index_count};
  auto low = desc.vertices.front().position;
  auto high = low;
  for (auto &vertex : desc.vertices) {
    auto &p = vertex.position;
    low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
    high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
  }
  mesh.gpu.center = (low + high) * 0.5f;
  for (auto &vertex : desc.vertices) {
    mesh.gpu.radius = std::max(mesh.gpu.radius, length(vertex.position - mesh.gpu.center));
  }

  {
    std::scoped_lock lock(impl.mutex);
    auto first_vertex = impl.vertex_ranges.take(mesh.vertices);
    if (!first_vertex) {
      return fail(Errc::out_of_memory);
    }
    auto first_index = impl.index_ranges.take(mesh.indices);
    if (!first_index) {
      impl.vertex_ranges.give(*first_vertex, mesh.vertices);
      return fail(Errc::out_of_memory);
    }
    mesh.gpu.first_vertex = *first_vertex;
    mesh.first_index = *first_index;
  }
  mesh.gpu.level_count = static_cast<u32>(levels.size());
  for (std::size_t i = 0; i < levels.size(); ++i) {
    mesh.gpu.first_index[i] = mesh.first_index + levels[i].first_index;
    mesh.gpu.index_count[i] = levels[i].index_count;
    mesh.gpu.error[i] = levels[i].error;
  }
  auto filled = impl.device.upload(
    impl.vertices,
    std::as_bytes(desc.vertices),
    u64{mesh.gpu.first_vertex} * sizeof(Vertex));
  if (filled) {
    filled = impl.device.upload(impl.indices, std::as_bytes(desc.indices), u64{mesh.first_index} * 4);
  }
  Mesh handle;
  if (filled) {
    handle = impl.meshes.add(mesh);
  }
  if (!handle) {
    std::scoped_lock lock(impl.mutex);
    impl.old_meshes.push_back({mesh, impl.frame_number});
    return fail(filled ? make_error_code(Errc::out_of_memory) : filled.error());
  }
  return handle;
}

void Renderer::destroy(Mesh mesh)
{
  MeshObject object;
  if (impl_->meshes.remove(mesh, object)) {
    std::scoped_lock lock(impl_->mutex);
    impl_->old_meshes.push_back({object, impl_->frame_number});
  }
}

Result<Material> Renderer::create_material(const MaterialDesc &desc)
{
  auto handle = impl_->materials.add({impl_->gpu_material(desc), desc.surface});
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  return handle;
}

void Renderer::update(Material material, const MaterialDesc &desc)
{
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->materials.find(material);
  require(object, "This material was destroyed or never existed");
  *object = {impl_->gpu_material(desc), desc.surface};
}

void Renderer::destroy(Material material)
{
  MaterialObject object;
  impl_->materials.remove(material, object);
}

RenderStats Renderer::stats()
{
  std::scoped_lock lock(impl_->mutex);
  impl_->read_counts();
  return impl_->stats;
}

Result<void> Renderer::draw(Frame &frame, const Scene &scene, Texture target)
{
  auto &impl = *impl_;
  auto &device = impl.device;
  require(scene.lights.size() <= light_limit, "A scene has more than 1024 lights");
  auto description = device.description(target);
  require(description.format == impl.options.target, "The target has another format than the Renderer was made for");
  auto width = description.width;
  auto height = description.height;
  auto aspect = static_cast<f32>(width) / static_cast<f32>(height);

  std::vector<GpuMesh> meshes;
  std::vector<GpuMaterial> materials;
  std::vector<Surface> surfaces;
  {
    std::scoped_lock lock(impl.mutex);
    impl.frame_number = frame.number();
    impl.collect_meshes();
    impl.read_counts();
  }
  impl.meshes.each([&](Mesh handle, const MeshObject &mesh) {
    meshes.resize(handle.index + 1);
    meshes[handle.index] = mesh.gpu;
  });
  {
    std::scoped_lock lock(impl.mutex);
    impl.materials.each([&](Material handle, const MaterialObject &material) {
      materials.resize(handle.index + 1);
      surfaces.resize(handle.index + 1);
      materials[handle.index] = material.gpu;
      surfaces[handle.index] = material.surface;
    });
  }

  // Blended instances come last, from far to near. The GPU picks among the others.
  std::vector<GpuInstance> instances;
  std::vector<std::pair<f32, GpuInstance>> blended;
  instances.reserve(scene.instances.size());
  u32 two_sided = 0;
  for (auto &instance : scene.instances) {
    bool exists = impl.meshes.find(instance.mesh) && impl.materials.find(instance.material) &&
      instance.mesh.index < meshes.size() && instance.material.index < materials.size();
    require(exists, "An instance names a mesh or material that was destroyed or never existed");
    GpuInstance out{instance.transform, instance.mesh.index, instance.material.index};
    if (surfaces[out.material] == Surface::blended) {
      auto &m = instance.transform;
      auto &c = meshes[out.mesh].center;
      Vec3 center{
        m[0] * c.x + m[1] * c.y + m[2] * c.z + m[3],
        m[4] * c.x + m[5] * c.y + m[6] * c.z + m[7],
        m[8] * c.x + m[9] * c.y + m[10] * c.z + m[11],
      };
      blended.emplace_back(length(center - scene.camera.position), out);
      continue;
    }
    two_sided += materials[out.material].flags != 0;
    instances.push_back(out);
  }
  auto count = static_cast<u32>(instances.size());
  std::ranges::stable_sort(blended, std::ranges::greater{}, [](const auto &entry) {
    return entry.first;
  });
  for (auto &entry : blended) {
    instances.push_back(entry.second);
  }

  std::vector<GpuLight> lights;
  for (auto &light : scene.lights) {
    bool spot = light.outer_angle > 0;
    auto outer = std::cos(light.outer_angle);
    lights.push_back({
      .position = light.position,
      .range = light.range,
      .color = light.color * light.intensity,
      .cos_outer = spot ? outer : -2,
      .direction = light.direction,
      .cos_inner = spot ? std::max(std::cos(light.inner_angle), outer + 1e-4f) : -1,
    });
  }
  if (auto reserved = impl.reserve_arguments(count * view_count); !reserved) {
    return reserved;
  }

  auto camera = camera_view(scene.camera, aspect);
  auto cascades = sun_cascades(scene.camera, aspect, scene.sun, impl.options.shadow_size);
  bool shadows = scene.sun.shadows && count;
  auto listed = [&]<class T>(const std::vector<T> &elements) {
    return elements.empty() ? no_index : frame.structured(std::span<const T>(elements));
  };
  FrameData data{
    .view_projection = camera.view_projection,
    .view = camera.view,
    .camera = scene.camera.position,
    .exposure = scene.exposure,
    .sun_direction = normalize(scene.sun.direction),
    .shadows = shadows,
    .sun_color = scene.sun.color * scene.sun.intensity,
    .shadow_map = device.sampled(impl.shadow_map),
    .zenith = scene.sky.zenith,
    .encode_srgb = !format_info(description.format).srgb,
    .horizon = scene.sky.horizon,
    .light_count = static_cast<u32>(lights.size()),
    .ground = scene.sky.ground,
    .clusters = device.sampled(impl.clusters),
    .projection = camera.projection,
    .size = {static_cast<f32>(width), static_cast<f32>(height)},
    .instances = listed(instances),
    .meshes = listed(meshes),
    .materials = listed(materials),
    .lights = listed(lights),
    .vertices = device.sampled(impl.vertices),
    .cluster_near = 0.5f,
    .cluster_far = 500,
  };
  for (u32 i = 0; i < cascade_count; ++i) {
    data.cascades[i] = cascades[i].matrix;
    data.cascade_texels[i] = cascades[i].texel;
    data.cascade_ends[i] = cascades[i].end;
  }
  auto frame_data = frame.uniforms(data);

  auto views = shadows ? view_count : 1;
  auto buckets = [&](u32 view) {
    return Buckets{view * count, count - two_sided, two_sided};
  };
  if (count) {
    {
      auto pass = frame.copy({.name = "Reset draws", .uses = {{impl.counts, Access::copy_destination}}});
      std::array<std::byte, count_bytes> zero{};
      pass.write(impl.counts, zero);
    }
    auto pass = frame.compute({
      .name = "Cull",
      .uses = {{impl.arguments, Access::storage}, {impl.counts, Access::storage}},
    });
    pass.bind(impl.pipelines.cull);
    pass.uniforms(1, frame_data);
    for (u32 view = 0; view < views; ++view) {
      CullView cull{
        .planes = view ? cascades[view - 1].planes : camera.planes,
        .level_scale = camera.projection.y * static_cast<f32>(height) / 2 / impl.options.level_error,
      };

      struct {
        u32 count;
        u32 arguments;
        u32 counts;
        u32 first_argument;
        u32 first_two_sided;
        u32 view;
      } constants{
        count,
        device.storage(impl.arguments),
        device.storage(impl.counts),
        view * count,
        count - two_sided,
        view,
      };

      pass.uniforms(2, cull);
      pass.constants(constants);
      pass.dispatch((count + 63) / 64);
    }
  }
  if (!lights.empty()) {
    auto pass = frame.compute({.name = "Light clusters", .uses = {{impl.clusters, Access::storage}}});
    pass.bind(impl.pipelines.clusters);
    pass.uniforms(1, frame_data);
    pass.constants(device.storage(impl.clusters));
    pass.dispatch(cluster_grid[0] / 4, cluster_grid[1] / 3, cluster_grid[2] / 4);
  }

  std::vector<Use> draws{{impl.arguments, Access::indirect}, {impl.counts, Access::indirect}};
  if (!count) {
    draws.clear();
  }
  for (u32 i = 0; shadows && i < cascade_count; ++i) {
    auto pass = frame.render({
      .name = "Sun shadows",
      .depth = {.texture = impl.shadow_map, .layer = i},
      .uses = draws,
    });
    impl.draw_instances(pass, impl.pipelines.shadow, i + 1, buckets(i + 1), frame_data);
  }

  auto depth = frame.temporary({.format = depth_format, .width = width, .height = height, .name = "Depth"});
  auto light = frame.temporary(
    {.format = light_format, .width = width, .height = height, .target = true, .name = "Light"});
  if (!depth || !light) {
    return fail(depth ? light.error() : depth.error());
  }
  {
    auto pass = frame.render({.name = "Depth", .depth = {.texture = *depth}, .uses = draws});
    if (count) {
      impl.draw_instances(pass, impl.pipelines.depth, 0, buckets(0), frame_data);
    }
  }
  {
    auto uses = draws;
    if (shadows) {
      uses.emplace_back(impl.shadow_map, Access::sampled);
    }
    if (!lights.empty()) {
      uses.emplace_back(impl.clusters, Access::sampled);
    }
    // The sky covers every pixel that no surface does.
    auto pass = frame.render({
      .name = "Surfaces",
      .colors = {{.texture = *light, .load = Load::discard}},
      .depth = {.texture = *depth, .load = Load::load, .read_only = true},
      .uses = uses,
    });
    pass.uniforms(1, frame_data);
    if (pass.bind(impl.pipelines.sky)) {
      pass.draw(3);
    }
    if (count) {
      impl.draw_instances(pass, impl.pipelines.surface, 0, buckets(0), frame_data);
    }
    pass.constants(0u);
    pass.indices(impl.indices);
    for (u32 i = count; i < instances.size(); ++i) {
      auto &mesh = meshes[instances[i].mesh];
      bool both = materials[instances[i].material].flags & two_sided_flag;
      if (pass.bind(both ? impl.pipelines.blended_two_sided : impl.pipelines.blended)) {
        pass.draw_constant(i);
        pass.draw_indexed(mesh.index_count[0], 1, mesh.first_index[0]);
      }
    }
  }
  {
    auto pass = frame.render({
      .name = "Tone map",
      .colors = {{.texture = target, .load = Load::discard}},
      .uses = {{*light, Access::sampled}},
    });
    pass.uniforms(1, frame_data);
    pass.constants(device.sampled(*light));
    if (pass.bind(impl.pipelines.tone_map)) {
      pass.draw(3);
    }
  }
  frame.release(*light);
  frame.release(*depth);
  if (count) {
    auto readback = frame.read_back(impl.counts);
    std::scoped_lock lock(impl.mutex);
    impl.counted.push_back({readback, count});
  }
  return {};
}

} // namespace dazzle
