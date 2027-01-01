#include "ranges.hpp"
#include "view.hpp"
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/render.hpp>
#include <AntialiasCS.h>
#include <ClustersCS.h>
#include <CullCS.h>
#include <CutoutPS.h>
#include <ExposureCS.h>
#include <GrowCS.h>
#include <HistogramCS.h>
#include <OcclusionCS.h>
#include <ScreenVS.h>
#include <ShrinkCS.h>
#include <SkyPS.h>
#include <SmoothCS.h>
#include <SurfacePS.h>
#include <SurfaceVS.h>
#include <ToneMapPS.h>
#include <algorithm>

namespace dazzle {

namespace {

using namespace detail;

constexpr Format light_format = Format::rgba16_float;
constexpr Format depth_format = Format::d32_float;
constexpr Format motion_format = Format::rg16_float;
/// Each level of the bloom is half as large as the one before.
constexpr u32 bloom_levels = 6;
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
  Pipeline occlusion;
  Pipeline smooth;
  Pipeline antialias;
  Pipeline shrink;
  Pipeline grow;
  Pipeline histogram;
  Pipeline exposure;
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

/// What the entries of effects.hlsl read.
struct EffectConstants {
  u32 source = no_index;
  u32 target = no_index;
  u32 depth = no_index;
  u32 motion = no_index;
  u32 history = no_index;
  u32 flag = 0;
  Vec2 size;
  f32 amount = 0;
};

/// Part of a sequence that fills the space between 0 and 1 evenly.
f32 halton(u32 index, u32 base)
{
  f32 out = 0;
  f32 part = 1;
  for (; index; index /= base) {
    part /= static_cast<f32>(base);
    out += part * static_cast<f32>(index % base);
  }
  return out;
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
  Buffer histogram;
  Buffer exposure;

  /// The last picture before tone mapping, and room for the next.
  std::array<Texture, 2> history;
  u32 width = 0;
  u32 height = 0;
  u32 step = 0;
  Matrix last_view_projection{};
  bool has_history = false;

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
  Result<void> remember_size(u32 next_width, u32 next_height);
  void effect(
    Frame &frame,
    std::string name,
    Pipeline pipeline,
    std::vector<Use> uses,
    EffectConstants constants,
    u64 frame_data);
  Result<Texture> bloom(Frame &frame, Texture light, u64 frame_data);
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
  for (auto buffer : {vertices, indices, arguments, counts, clusters, histogram, exposure}) {
    device.destroy(buffer);
  }
  device.destroy(shadow_map);
  device.destroy(history[0]);
  device.destroy(history[1]);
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
  pipelines.occlusion = keep(device.create_pipeline(ComputePipelineDesc{embedded(OcclusionCS), "Occlusion"}));
  pipelines.smooth = keep(device.create_pipeline(ComputePipelineDesc{embedded(SmoothCS), "Smooth"}));
  pipelines.antialias = keep(device.create_pipeline(ComputePipelineDesc{embedded(AntialiasCS), "Antialias"}));
  pipelines.shrink = keep(device.create_pipeline(ComputePipelineDesc{embedded(ShrinkCS), "Shrink"}));
  pipelines.grow = keep(device.create_pipeline(ComputePipelineDesc{embedded(GrowCS), "Grow"}));
  pipelines.histogram = keep(device.create_pipeline(ComputePipelineDesc{embedded(HistogramCS), "Histogram"}));
  pipelines.exposure = keep(device.create_pipeline(ComputePipelineDesc{embedded(ExposureCS), "Exposure"}));
  GraphicsPipelineDesc screen{.vertex = embedded(ScreenVS), .cull = Cull::none};
  auto sky = screen;
  sky.pixel = embedded(SkyPS);
  sky.colors = {{light_format}, {motion_format}};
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
    surface.colors = {{light_format}, {motion_format}};
    surface.depth_write = false;
    // Whatever shows was already found, including the holes of cutouts.
    surface.depth_compare = Compare::equal;
    surface.name = "Surface";
    pipelines.surface[both] = keep(device.create_pipeline(surface));
    surface.colors = {{light_format, Blend::alpha}, {.format = motion_format, .write_mask = 0}};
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
  std::vector<u32> zero(128);
  histogram = keep(device.create_buffer({.size = 512, .stride = 4, .storage = true, .name = "Histogram"}));
  exposure = keep(device.create_buffer({.size = 4, .stride = 4, .storage = true, .name = "Exposure"}));
  if (histogram) {
    if (auto cleared = device.upload(histogram, std::as_bytes(std::span(zero))); !cleared) {
      return cleared;
    }
  }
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

Result<void> Renderer::Impl::remember_size(u32 next_width, u32 next_height)
{
  if (next_width == width && next_height == height) {
    return {};
  }
  width = 0;
  height = 0;
  has_history = false;
  for (auto &texture : history) {
    device.destroy(texture);
    texture = {};
    auto made = device.create_texture({
      .format = light_format,
      .width = next_width,
      .height = next_height,
      .storage = true,
      .name = "History",
    });
    if (!made) {
      return fail(made.error());
    }
    texture = *made;
  }
  width = next_width;
  height = next_height;
  return {};
}

void Renderer::Impl::effect(
  Frame &frame,
  std::string name,
  Pipeline pipeline,
  std::vector<Use> uses,
  EffectConstants constants,
  u64 frame_data)
{
  auto pass = frame.compute({.name = std::move(name), .uses = std::move(uses)});
  pass.bind(pipeline);
  pass.uniforms(1, frame_data);
  pass.constants(constants);
  auto groups = [](f32 size) {
    return (static_cast<u32>(size) + 7) / 8;
  };
  pass.dispatch(groups(constants.size.x), groups(constants.size.y));
}

Result<Texture> Renderer::Impl::bloom(Frame &frame, Texture light, u64 frame_data)
{
  auto level_size = [&](u32 level) {
    return Vec2{
      static_cast<f32>(std::max(1u, width >> (level + 1))),
      static_cast<f32>(std::max(1u, height >> (level + 1)))};
  };
  std::vector<Texture> levels;
  for (u32 i = 0; i < bloom_levels; ++i) {
    auto size = level_size(i);
    auto made = frame.temporary({
      .format = light_format,
      .width = static_cast<u32>(size.x),
      .height = static_cast<u32>(size.y),
      .storage = true,
      .name = "Bloom",
    });
    if (!made) {
      return made;
    }
    levels.push_back(*made);
    auto source = i ? levels[i - 1] : light;
    effect(
      frame,
      "Bloom shrink",
      pipelines.shrink,
      {{source, Access::sampled}, {levels[i], Access::storage}},
      {.source = device.sampled(source), .target = device.storage(levels[i]), .flag = i == 0, .size = size},
      frame_data);
  }
  for (u32 i = bloom_levels - 1; i-- > 0;) {
    effect(
      frame,
      "Bloom grow",
      pipelines.grow,
      {{levels[i + 1], Access::sampled}, {levels[i], Access::storage}},
      {
        .source = device.sampled(levels[i + 1]),
        .target = device.storage(levels[i]),
        .size = level_size(i),
        .amount = 0.6f,
      },
      frame_data);
    frame.release(levels[i + 1]);
  }
  return levels[0];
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
    GpuInstance out{
      instance.transform,
      instance.last_transform.value_or(instance.transform),
      instance.mesh.index,
      instance.material.index,
    };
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

  if (auto remembered = impl.remember_size(width, height); !remembered) {
    return remembered;
  }
  auto camera = camera_view(scene.camera, aspect);
  bool continues = impl.has_history && !scene.cut;
  auto target_size = Vec2{static_cast<f32>(width), static_cast<f32>(height)};
  ++impl.step;
  Vec2 jitter;
  if (impl.options.antialiasing) {
    auto place = impl.step % 8 + 1;
    jitter = {(halton(place, 2) * 2 - 1) / target_size.x, (halton(place, 3) * 2 - 1) / target_size.y};
  }
  Result<Texture> occlusion = Texture{};
  Result<Texture> rough_occlusion = Texture{};
  if (impl.options.ambient_occlusion) {
    TextureDesc desc{.format = Format::r8_unorm, .width = width, .height = height, .storage = true};
    desc.name = "Occlusion";
    rough_occlusion = frame.temporary(desc);
    occlusion = frame.temporary(desc);
    if (!occlusion || !rough_occlusion) {
      return fail(occlusion ? rough_occlusion.error() : occlusion.error());
    }
  }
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
    .size = target_size,
    .instances = listed(instances),
    .meshes = listed(meshes),
    .materials = listed(materials),
    .lights = listed(lights),
    .vertices = device.sampled(impl.vertices),
    .cluster_near = 0.5f,
    .cluster_far = 500,
    .near_distance = scene.camera.near_distance,
    .last_view_projection = continues ? impl.last_view_projection : camera.view_projection,
    .jitter = jitter,
    .step = impl.step,
    .occlusion = *occlusion ? device.sampled(*occlusion) : no_index,
    .auto_exposure = impl.options.automatic_exposure ? device.sampled(impl.exposure) : no_index,
    .bloom = impl.options.bloom,
  };
  impl.last_view_projection = camera.view_projection;
  impl.has_history = true;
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
  auto motion = frame.temporary(
    {.format = motion_format, .width = width, .height = height, .target = true, .name = "Motion"});
  for (auto *made : {&depth, &light, &motion}) {
    if (!*made) {
      return fail(made->error());
    }
  }
  {
    auto pass = frame.render({.name = "Depth", .depth = {.texture = *depth}, .uses = draws});
    if (count) {
      impl.draw_instances(pass, impl.pipelines.depth, 0, buckets(0), frame_data);
    }
  }
  if (*occlusion) {
    impl.effect(
      frame,
      "Occlusion",
      impl.pipelines.occlusion,
      {{*depth, Access::sampled}, {*rough_occlusion, Access::storage}},
      {.target = device.storage(*rough_occlusion), .depth = device.sampled(*depth), .size = target_size},
      frame_data);
    impl.effect(
      frame,
      "Smooth occlusion",
      impl.pipelines.smooth,
      {{*depth, Access::sampled}, {*rough_occlusion, Access::sampled}, {*occlusion, Access::storage}},
      {
        .source = device.sampled(*rough_occlusion),
        .target = device.storage(*occlusion),
        .depth = device.sampled(*depth),
        .size = target_size,
      },
      frame_data);
  }
  {
    auto uses = draws;
    if (*occlusion) {
      uses.emplace_back(*occlusion, Access::sampled);
    }
    if (shadows) {
      uses.emplace_back(impl.shadow_map, Access::sampled);
    }
    if (!lights.empty()) {
      uses.emplace_back(impl.clusters, Access::sampled);
    }
    // The sky covers every pixel that no surface does.
    auto pass = frame.render({
      .name = "Surfaces",
      .colors = {{.texture = *light, .load = Load::discard}, {.texture = *motion, .load = Load::discard}},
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
  auto finished = *light;
  if (impl.options.antialiasing) {
    auto past = impl.history[impl.step % 2];
    finished = impl.history[(impl.step + 1) % 2];
    std::vector<Use> uses{
      {*light, Access::sampled},
      {*motion, Access::sampled},
      {*depth, Access::sampled},
      {finished, Access::storage},
    };
    if (continues) {
      uses.emplace_back(past, Access::sampled);
    }
    impl.effect(
      frame,
      "Antialias",
      impl.pipelines.antialias,
      uses,
      {
        .source = device.sampled(*light),
        .target = device.storage(finished),
        .depth = device.sampled(*depth),
        .motion = device.sampled(*motion),
        .history = device.sampled(past),
        .flag = continues,
        .size = target_size,
      },
      frame_data);
  }
  if (impl.options.automatic_exposure) {
    impl.effect(
      frame,
      "Histogram",
      impl.pipelines.histogram,
      {{finished, Access::sampled}, {impl.histogram, Access::storage}},
      {.source = device.sampled(finished), .target = device.storage(impl.histogram), .size = target_size},
      frame_data);
    // A bright place blinds for about half a second.
    impl.effect(
      frame,
      "Exposure",
      impl.pipelines.exposure,
      {{impl.histogram, Access::storage}, {impl.exposure, Access::storage}},
      {
        .source = device.storage(impl.histogram),
        .target = device.storage(impl.exposure),
        .flag = continues,
        .size = {1, 1},
        .amount = 1 - std::exp(-std::max(scene.seconds, 0.0f) * 3),
      },
      frame_data);
  }
  Result<Texture> bloom = Texture{};
  if (impl.options.bloom > 0) {
    bloom = impl.bloom(frame, finished, frame_data);
    if (!bloom) {
      return fail(bloom.error());
    }
  }
  {
    std::vector<Use> uses{{finished, Access::sampled}};
    if (*bloom) {
      uses.emplace_back(*bloom, Access::sampled);
    }
    if (impl.options.automatic_exposure) {
      uses.emplace_back(impl.exposure, Access::sampled);
    }
    auto pass = frame.render({
      .name = "Tone map",
      .colors = {{.texture = target, .load = Load::discard}},
      .uses = uses,
    });
    pass.uniforms(1, frame_data);
    pass.constants(std::array<u32, 2>{device.sampled(finished), *bloom ? device.sampled(*bloom) : no_index});
    if (pass.bind(impl.pipelines.tone_map)) {
      pass.draw(3);
    }
  }
  for (auto texture : {*bloom, *occlusion, *rough_occlusion, *motion}) {
    if (texture) {
      frame.release(texture);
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
