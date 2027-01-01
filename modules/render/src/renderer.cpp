#include "bounds.hpp"
#include "environment.hpp"
#include "meshlets.hpp"
#include "ranges.hpp"
#include "view.hpp"
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/render.hpp>
#include <AntialiasCS.h>
#include <ClustersCS.h>
#include <CullCS.h>
#include <MeshletsCS.h>
#include <CutoutPS.h>
#include <ExposureCS.h>
#include <GrowCS.h>
#include <HistogramCS.h>
#include <OcclusionCS.h>
#include <ParticlePS.h>
#include <EmitterVS.h>
#include <CloudNoiseCS.h>
#include <CloudsCS.h>
#include <CloudShadowCS.h>
#include <CloudsPS.h>
#include <CloudVolumeCS.h>
#include <ParticleVS.h>
#include <PoseCS.h>
#include <PyramidCS.h>
#include <ScreenVS.h>
#include <ShrinkCS.h>
#include <SkyPS.h>
#include <SmoothCS.h>
#include <SurfacePS.h>
#include <ScatterPS.h>
#include <SurfacePSSkin.h>
#include <SurfacePSTraced.h>
#include <SurfacePSTracedSkin.h>
#include <SurfaceVS.h>
#include <ToneMapPS.h>
#include <UnrollCS.h>
#include <HalveCS.h>
#include <BlurCS.h>
#include <BounceCS.h>
#include <GatherCS.h>
#include <SpreadCS.h>
#include <algorithm>
#include <bit>
#include <numeric>
#include <optional>

namespace dazzle {

namespace {

using namespace detail;

constexpr Format light_format = Format::rgba16_float;
constexpr Format depth_format = Format::d32_float;
constexpr Format motion_format = Format::rg16_float;
/// A material plus 1, and its colour.
constexpr Format skin_format = Format::rg32_uint;
/// Each level of the bloom is half as large as the one before.
constexpr u32 bloom_levels = 6;
/// The camera and the cascades of the sun. The maps of other lights come after them, and last of all what the camera
/// turns out to see after a second look.
constexpr u32 sun_views = 1 + cascade_count;
/// No device prepares more frames ahead than this.
constexpr u64 frame_delay = 4;

struct MeshObject {
  GpuMesh gpu;
  u32 vertices = 0;
  u32 first_index = 0;
  u32 indices = 0;
  u32 skins = 0;
  u32 morph_vertices = 0;
  u32 first_meshlet = 0;
  u32 meshlets = 0;
  /// What the level with the most of them needs.
  u32 jobs = 0;
  MeshBounds bounds;
  /// Empty without ray-traced light.
  RayMesh rays;
};

struct MaterialObject {
  GpuMaterial gpu;
  Surface surface = Surface::solid;
  /// Textures whose index may change, in the order of the maps in GpuMaterial.
  std::array<Texture, 5> streamed{};
};

struct EnvironmentObject {
  Texture picture;
  Texture cube;
  std::array<std::array<f32, 4>, 9> waves{};
  /// Whether the cube holds the picture yet.
  bool ready = false;
};

struct OldMesh {
  MeshObject mesh;
  u64 frame = 0;
};

struct Pipelines {
  Pipeline cull;
  Pipeline meshlets;
  Pipeline pyramid;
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
  Pipeline particles;
  Pipeline emitters;
  Pipeline cloud_noise;
  Pipeline clouds;
  Pipeline cloud_shadow;
  Pipeline cloud_volume;
  Pipeline cloud_cover;
  /// Surfaces that also write what the last one needs to let light spread in skin.
  std::array<Pipeline, 2> surface_skin{};
  Pipeline scatter;
  Pipeline pose;
  Pipeline bounce;
  Pipeline gather;
  Pipeline spread;
  Pipeline unroll;
  Pipeline halve;
  Pipeline blur;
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

/// What the entries of clouds.hlsl read.
struct CloudConstants {
  u32 target = no_index;
  u32 noise = no_index;
  u32 history = no_index;
  u32 steps = 64;
  Vec2 size;
  f32 bottom = 0;
  f32 top = 0;
  Vec3 offset;
  f32 cover = 0;
  f32 density = 0;
  f32 scale = 1;
  Vec2 center;
  f32 reach = 1;
  u32 guide = no_index;
  u32 last_guide = no_index;
};

/// What the entries of bounce.hlsl read.
struct BounceConstants {
  u32 source = no_index;
  u32 target = no_index;
  u32 guide = no_index;
  u32 last_guide = no_index;
  u32 history = no_index;
  Vec2 size;
  u32 step = 0;
  u32 recent = no_index;
  u32 last_recent = no_index;
};

/// A layer needs some height.
f32 cloud_top(const Clouds &clouds)
{
  return std::max(clouds.top, clouds.bottom + 1);
}

/// A mesh that rays can hit, and the frame that built it.
struct BuiltMesh {
  Mesh mesh;
  u64 frame = 0;
};

/// An instance that joints or morph targets move, as rays see it. The next picture uses it again for the same mesh.
struct PosedMesh {
  Mesh mesh;
  /// Like MorphVertex.
  Buffer vertices;
  RayMesh rays;
  /// When it was last in a picture.
  u64 frame = 0;
  u32 updates = 0;
};

/// Vertices that the GPU has to move before rays can hit them.
struct PoseJob {
  u32 instance = 0;
  u32 vertices = 0;
  /// In Impl::posed.
  std::size_t place = 0;
};

/// What is in front of see-through things: places across the picture and cloud_slices distances.
constexpr u32 cloud_volume_width = 160;
constexpr u32 cloud_volume_height = 88;
constexpr u32 cloud_slices = 64;

/// Texels along the side of the shadows of clouds, and half of that side in metres.
constexpr u32 cloud_shadow_size = 768;
constexpr f32 cloud_shadow_reach = 20000;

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
  Buffer skins;
  Buffer morphs;
  Buffer meshlets;
  /// 0, 1, 2 and so on, from which each draw reads its instance.
  Buffer numbers;
  u32 number_limit = 0;
  Buffer arguments;
  u32 argument_limit = 0;
  /// Meshlets to look at, and for each view how often to dispatch.
  Buffer jobs;
  u32 job_limit = 0;
  Buffer dispatches;
  Buffer counts;
  Buffer clusters;
  Texture shadow_map;
  Buffer histogram;
  Buffer exposure;
  /// One number for each material.
  Buffer detail_buffer;
  u32 detail_limit = 0;
  Texture light_shadow_map;
  /// One number for each instance: whether the first look found it hidden.
  Buffer hidden;
  u32 hidden_limit = 0;
  /// The farthest depth in ever larger blocks of the picture.
  Texture pyramid;
  TextureDesc pyramid_desc;
  CameraView last_camera;
  f32 last_near = 0;

  /// The last picture before tone mapping, and room for the next.
  std::array<Texture, 2> history;
  /// Bounced light with the number of pictures in it, and the normals and distances there. Half the size of the
  /// picture, for the last one and the next.
  /// Shapes that clouds are made of, and what they looked like in this picture and the last.
  Texture cloud_noise;
  std::array<Texture, 2> clouds;
  /// Where each look at them ended, and how far away they were.
  std::array<Texture, 2> cloud_guides;
  Texture cloud_shadow;
  Texture cloud_volume;
  /// The step that last drew them.
  u32 clouds_step = 0;
  std::array<Texture, 2> bounced;
  std::array<Texture, 2> guides;
  /// An average over fewer pictures, which follows changes faster.
  std::array<Texture, 2> recent;
  RayScene ray_scene;
  u32 ray_limit = 0;
  std::vector<PosedMesh> posed;
  /// Meshes that may still shrink.
  std::vector<BuiltMesh> built;
  u32 width = 0;
  u32 height = 0;
  u32 step = 0;
  Matrix last_view_projection{};
  bool has_history = false;

  /// Guards everything below.
  std::mutex mutex;
  Ranges vertex_ranges;
  Ranges index_ranges;
  Ranges skin_ranges;
  Ranges morph_ranges;
  Ranges meshlet_ranges;
  Pool<MeshObject, MeshTag> meshes;
  Pool<MaterialObject, MaterialTag> materials;
  Pool<EnvironmentObject, EnvironmentTag> environments;
  std::vector<OldMesh> old_meshes;
  /// New ones that rays cannot hit yet.
  std::vector<Mesh> unbuilt;
  u64 frame_number = 0;

  struct Counted {
    Readback readback;
    u32 instances = 0;
    u32 last_view = 0;
  };

  std::vector<Counted> counted;
  /// What the materials of a frame needed of their textures.
  std::vector<Readback> measured;
  std::vector<f32> detail;
  RenderStats stats;

  Impl(Device &device, const RendererOptions &options)
      : device(device), options(options), vertex_ranges(options.vertex_limit), index_ranges(options.index_limit),
        skin_ranges(options.skin_limit), morph_ranges(options.morph_limit),
        meshlet_ranges(detail::meshlet_limit(options.index_limit))
  {
  }

  ~Impl();
  Result<void> open();
  Result<void> make_pipelines();

  /// With instances that show one side and instances that show both.
  u32 view_limit() const
  {
    return sun_views + options.light_shadows + 1;
  }

  Result<void> reserve_numbers(u32 instances);
  Result<void> reserve_detail(u32 count);
  Result<void> reserve_arguments(u32 instances, u32 draws, u32 looks);
  void build_pyramid(Frame &frame, Texture depth);
  Result<void> remember_size(u32 next_width, u32 next_height);
  void effect(
    Frame &frame,
    std::string name,
    Pipeline pipeline,
    std::vector<Use> uses,
    EffectConstants constants,
    u64 frame_data);
  Result<Texture> bloom(Frame &frame, Texture light, u64 frame_data);
  Result<void> prepare(Frame &frame, EnvironmentObject &environment);
  /// Get the textures for clouds ready, for pictures of this size.
  Result<void> prepare_clouds(Frame &frame, u32 picture_width, u32 picture_height);
  /// Returns what lays them over the picture.
  CloudConstants draw_clouds(
    Frame &frame,
    const Scene &scene,
    Texture depth,
    bool continues,
    Texture sky,
    std::optional<Vec2> shadow_center,
    bool volume,
    u64 frame_data);
  /// Whether light bounces.
  bool traces() const;
  /// Whether anything needs rays.
  bool uses_rays() const;
  Result<void> reserve_rays(std::size_t instances);
  /// Find a place for the vertices of an instance with this pose, or make one.
  Result<std::size_t> take_posed(Mesh handle, const MeshObject &mesh, u64 number);
  void pose_meshes(Frame &frame, std::span<const PoseJob> jobs, u64 frame_data);
  void build_rays(Frame &frame, std::span<const RayInstance> instances);
  void bounce(
    Frame &frame,
    Texture depth,
    const std::array<Texture, 2> &rooms,
    Texture past,
    bool continues,
    std::span<const Use> more,
    u64 frame_data);
  bool take_room(MeshObject &mesh);
  void give_back(const MeshObject &mesh);
  void collect_meshes();
  void read_counts();
  void read_detail();
  MaterialObject make_material(const MaterialDesc &desc) const;
  void draw_instances(
    RenderPass &pass,
    const std::array<Pipeline, 2> &pipelines,
    u32 view,
    u32 list,
    const Buckets &buckets,
    u64 frame_data);
};

Renderer::Impl::~Impl()
{
  for (auto buffer :
    {vertices,
      indices,
      skins,
      morphs,
      meshlets,
      numbers,
      arguments,
      jobs,
      dispatches,
      counts,
      clusters,
      histogram,
      exposure,
      detail_buffer,
      hidden}) {
    device.destroy(buffer);
  }
  device.destroy(shadow_map);
  device.destroy(light_shadow_map);
  device.destroy(pyramid);
  device.destroy(history[0]);
  device.destroy(history[1]);
  for (auto texture :
    {bounced[0],
      bounced[1],
      guides[0],
      guides[1],
      recent[0],
      recent[1],
      clouds[0],
      clouds[1],
      cloud_noise,
      cloud_guides[0],
      cloud_guides[1],
      cloud_volume,
      cloud_shadow}) {
    device.destroy(texture);
  }
  device.destroy(ray_scene);
  for (auto &entry : posed) {
    device.destroy(entry.rays);
    device.destroy(entry.vertices);
  }
  meshes.each([&](Mesh, const MeshObject &mesh) {
    device.destroy(mesh.rays);
  });
  for (auto &old : old_meshes) {
    device.destroy(old.mesh.rays);
  }
  environments.each([&](Environment, const EnvironmentObject &environment) {
    device.destroy(environment.picture);
    device.destroy(environment.cube);
  });
  auto &p = pipelines;
  for (auto pipeline :
    {p.cull,
      p.meshlets,
      p.pyramid,
      p.occlusion,
      p.smooth,
      p.antialias,
      p.shrink,
      p.grow,
      p.histogram,
      p.exposure,
      p.clusters,
      p.sky,
      p.tone_map,
      p.blended,
      p.blended_two_sided,
      p.particles,
      p.emitters,
      p.cloud_noise,
      p.clouds,
      p.cloud_shadow,
      p.cloud_volume,
      p.cloud_cover,
      p.surface_skin[0],
      p.surface_skin[1],
      p.scatter,
      p.pose,
      p.bounce,
      p.gather,
      p.spread,
      p.unroll,
      p.halve,
      p.blur}) {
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
  pipelines.meshlets = keep(device.create_pipeline(ComputePipelineDesc{embedded(MeshletsCS), "Meshlets"}));
  pipelines.pyramid = keep(device.create_pipeline(ComputePipelineDesc{embedded(PyramidCS), "Depth pyramid"}));
  pipelines.clusters = keep(device.create_pipeline(ComputePipelineDesc{embedded(ClustersCS), "Light clusters"}));
  if (traces()) {
    pipelines.bounce = keep(device.create_pipeline(ComputePipelineDesc{embedded(BounceCS), "Bounce"}));
    pipelines.gather = keep(device.create_pipeline(ComputePipelineDesc{embedded(GatherCS), "Gather"}));
    pipelines.spread = keep(device.create_pipeline(ComputePipelineDesc{embedded(SpreadCS), "Spread"}));
  }
  pipelines.unroll = keep(device.create_pipeline(ComputePipelineDesc{embedded(UnrollCS), "Unroll environment"}));
  pipelines.halve = keep(device.create_pipeline(ComputePipelineDesc{embedded(HalveCS), "Halve environment"}));
  pipelines.blur = keep(device.create_pipeline(ComputePipelineDesc{embedded(BlurCS), "Blur environment"}));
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
  // All of these only add to the picture, and one leaves its motion alone.
  auto cover = screen;
  cover.pixel = embedded(CloudsPS);
  cover.colors = {{light_format, Blend::premultiplied}, {motion_format, Blend::alpha}};
  cover.depth = depth_format;
  cover.depth_write = false;
  cover.depth_compare = Compare::always;
  cover.name = "Cloud cover";
  pipelines.cloud_cover = keep(device.create_pipeline(cover));
  cover.pixel = embedded(ScatterPS);
  cover.colors = {{light_format, Blend::add}, {.format = motion_format, .write_mask = 0}};
  cover.name = "Scatter";
  pipelines.scatter = keep(device.create_pipeline(cover));
  GraphicsPipelineDesc particles{
    .vertex = embedded(ParticleVS),
    .pixel = embedded(ParticlePS),
    .colors = {{light_format, Blend::premultiplied}, {.format = motion_format, .write_mask = 0}},
    .depth = depth_format,
    .depth_write = false,
    .cull = Cull::none,
    .name = "Particles",
  };
  pipelines.particles = keep(device.create_pipeline(particles));
  particles.vertex = embedded(EmitterVS);
  particles.name = "Emitters";
  pipelines.emitters = keep(device.create_pipeline(particles));
  pipelines.cloud_noise = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudNoiseCS), "Cloud noise"}));
  pipelines.clouds = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudsCS), "Clouds"}));
  pipelines.cloud_shadow = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudShadowCS), "Cloud shadows"}));
  pipelines.cloud_volume = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudVolumeCS), "Cloud volume"}));
  if (uses_rays()) {
    pipelines.pose = keep(device.create_pipeline(ComputePipelineDesc{embedded(PoseCS), "Pose"}));
  }
  for (u32 both : {0u, 1u}) {
    GraphicsPipelineDesc depth{
      .vertex = embedded(SurfaceVS),
      .inputs = {{.semantic = "INSTANCE", .format = Format::r32_uint, .per_instance = true}},
      .depth = depth_format,
    };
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
    bool traced = options.ray_traced_reflections && uses_rays();
    surface.pixel = traced ? embedded(SurfacePSTraced) : embedded(SurfacePS);
    surface.colors = {{light_format}, {motion_format}};
    surface.depth_write = false;
    // Whatever shows was already found, including the holes of cutouts.
    surface.depth_compare = Compare::equal;
    surface.name = "Surface";
    pipelines.surface[both] = keep(device.create_pipeline(surface));
    auto skin = surface;
    skin.pixel = traced ? embedded(SurfacePSTracedSkin) : embedded(SurfacePSSkin);
    skin.colors = {{light_format}, {motion_format}, {light_format}, {skin_format}};
    skin.name = "Surface with skin";
    pipelines.surface_skin[both] = keep(device.create_pipeline(skin));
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
  indices = keep(device.create_buffer({.size = u64{options.index_limit} * 4, .stride = 4, .name = "Indices"}));
  skins = keep(device.create_buffer(
    {.size = u64{std::max(options.skin_limit, 1u)} * sizeof(SkinVertex),
      .stride = sizeof(SkinVertex),
      .name = "Skins"}));
  morphs = keep(device.create_buffer({
    .size = u64{std::max(options.morph_limit, 1u)} * sizeof(MorphVertex),
    .stride = sizeof(MorphVertex),
    .name = "Morphs",
  }));
  if (options.meshlets) {
    meshlets = keep(device.create_buffer({
      .size = u64{detail::meshlet_limit(options.index_limit)} * sizeof(GpuMeshlet),
      .stride = sizeof(GpuMeshlet),
      .name = "Meshlets",
    }));
  }
  dispatches = keep(device.create_buffer({
    .size = u64{view_limit()} * sizeof(DispatchArguments),
    .stride = sizeof(DispatchArguments),
    .storage = true,
    .name = "Meshlet dispatches",
  }));
  counts = keep(device.create_buffer({
    .size = u64{view_limit()} * sizeof(DrawCounts),
    .stride = sizeof(DrawCounts),
    .storage = true,
    .name = "Draw counts",
  }));
  constexpr u32 cluster_count = cluster_grid[0] * cluster_grid[1] * cluster_grid[2];
  clusters = keep(device.create_buffer(
    {.size = cluster_count * cluster_words * 4, .stride = 4, .storage = true, .name = "Light clusters"}));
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
  if (options.light_shadows) {
    light_shadow_map = keep(device.create_texture({
      .format = depth_format,
      .width = options.light_shadow_size,
      .height = options.light_shadow_size,
      .layers = options.light_shadows,
      .name = "Light shadows",
    }));
  }
  return result;
}

Result<void> Renderer::Impl::reserve_detail(u32 count)
{
  if (count <= detail_limit) {
    return {};
  }
  auto limit = std::max({count, detail_limit * 2, 256u});
  std::vector<u32> nothing(limit);
  auto made = device.create_buffer({.size = u64{limit} * 4, .stride = 4, .storage = true, .name = "Texture detail"});
  if (!made) {
    return fail(made.error());
  }
  if (auto cleared = device.upload(*made, std::as_bytes(std::span(nothing))); !cleared) {
    device.destroy(*made);
    return cleared;
  }
  device.destroy(detail_buffer);
  detail_buffer = *made;
  detail_limit = limit;
  return {};
}

Result<void> Renderer::Impl::reserve_numbers(u32 instances)
{
  if (numbers && instances <= number_limit) {
    return {};
  }
  std::vector<u32> all_numbers(std::max({instances, number_limit * 2, 1024u}));
  std::iota(all_numbers.begin(), all_numbers.end(), 0u);
  auto made = device.create_buffer(std::span<const u32>(all_numbers), "Instance numbers");
  if (!made) {
    return fail(made.error());
  }
  device.destroy(numbers);
  numbers = *made;
  number_limit = static_cast<u32>(all_numbers.size());
  return {};
}

Result<void> Renderer::Impl::reserve_arguments(u32 instances, u32 draws, u32 looks)
{
  if (instances > hidden_limit) {
    auto limit = std::max({instances, hidden_limit * 2, 1024u});
    auto made = device.create_buffer({.size = u64{limit} * 4, .stride = 4, .storage = true, .name = "Hidden"});
    if (!made) {
      return fail(made.error());
    }
    device.destroy(hidden);
    hidden = *made;
    hidden_limit = limit;
  }
  if (looks > job_limit) {
    auto limit = std::max({looks, job_limit * 2, 256u});
    auto made = device.create_buffer({
      .size = u64{limit} * sizeof(MeshletJob),
      .stride = sizeof(MeshletJob),
      .storage = true,
      .name = "Meshlet jobs",
    });
    if (!made) {
      return fail(made.error());
    }
    device.destroy(jobs);
    jobs = *made;
    job_limit = limit;
  }
  if (draws <= argument_limit) {
    return {};
  }
  auto limit = std::max({draws, argument_limit * 2, 1024u});
  auto made = device.create_buffer({
    .size = u64{limit} * sizeof(BatchedArguments),
    .stride = sizeof(BatchedArguments),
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
  auto half = [](u32 size) {
    return std::bit_floor(std::max(size, 2u) - 1);
  };
  pyramid_desc = {
    .format = Format::r32_float,
    .width = half(next_width),
    .height = half(next_height),
    .mips = 0,
    .storage = true,
    .name = "Depth pyramid",
  };
  device.destroy(pyramid);
  pyramid = {};
  auto blocks = device.create_texture(pyramid_desc);
  if (!blocks) {
    return fail(blocks.error());
  }
  pyramid = *blocks;
  pyramid_desc = device.description(pyramid);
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
  for (auto *pair : {&bounced, &guides, &recent}) {
    for (auto &texture : *pair) {
      if (!traces()) {
        break;
      }
      device.destroy(texture);
      texture = {};
      auto made = device.create_texture({
        .format = light_format,
        .width = (next_width + 1) / 2,
        .height = (next_height + 1) / 2,
        .storage = true,
        .name = "Bounced light",
      });
      if (!made) {
        return fail(made.error());
      }
      texture = *made;
    }
  }
  width = next_width;
  height = next_height;
  return {};
}

void Renderer::Impl::build_pyramid(Frame &frame, Texture depth)
{
  struct {
    u32 source;
    u32 target;
    std::array<u32, 2> source_size;
    std::array<u32, 2> size;
  } constants{};

  auto drawn = device.description(depth);
  constants.size = {drawn.width, drawn.height};
  for (u32 i = 0; i < pyramid_desc.mips; ++i) {
    TextureRange from{.mip = i ? i - 1 : 0, .mips = 1};
    auto source = i ? pyramid : depth;
    auto pass = frame.compute({
      .name = "Depth pyramid",
      .uses = {{source, Access::sampled, from}, {pyramid, Access::storage, {.mip = i, .mips = 1}}},
    });
    constants.source = device.sampled(source, from);
    constants.target = device.storage(pyramid, i);
    constants.source_size = constants.size;
    constants.size = {std::max(1u, pyramid_desc.width >> i), std::max(1u, pyramid_desc.height >> i)};
    pass.bind(pipelines.pyramid);
    pass.constants(constants);
    pass.dispatch((constants.size[0] + 7) / 8, (constants.size[1] + 7) / 8);
  }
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

Result<void> Renderer::Impl::prepare_clouds(Frame &frame, u32 picture_width, u32 picture_height)
{
  if (!cloud_noise) {
    constexpr u32 size = 64;
    auto made = device.create_texture({
      .kind = TextureKind::volume,
      .format = Format::rg8_unorm,
      .width = size,
      .height = size,
      .depth = size,
      .storage = true,
      .name = "Cloud noise",
    });
    if (!made) {
      return fail(made.error());
    }
    cloud_noise = *made;
    auto pass = frame.compute({.name = "Cloud noise", .uses = {{cloud_noise, Access::storage}}});
    pass.bind(pipelines.cloud_noise);
    pass.constants(CloudConstants{.target = device.storage(cloud_noise)});
    pass.dispatch(size / 4, size / 4, size / 4);
  }
  if (!cloud_shadow) {
    auto made = device.create_texture({
      .format = Format::rgba8_unorm,
      .width = cloud_shadow_size,
      .height = cloud_shadow_size,
      .storage = true,
      .name = "Cloud shadows",
    });
    if (!made) {
      return fail(made.error());
    }
    cloud_shadow = *made;
  }
  if (!cloud_volume) {
    auto made = device.create_texture({
      .kind = TextureKind::volume,
      .format = Format::rgba16_float,
      .width = cloud_volume_width,
      .height = cloud_volume_height,
      .depth = cloud_slices,
      .storage = true,
      .name = "Cloud volume",
    });
    if (!made) {
      return fail(made.error());
    }
    cloud_volume = *made;
  }
  auto half_width = (picture_width + 1) / 2;
  auto half_height = (picture_height + 1) / 2;
  Texture *kept[] = {&clouds[0], &clouds[1], &cloud_guides[0], &cloud_guides[1]};
  for (auto *texture : kept) {
    bool fits = *texture && device.description(*texture).width == half_width &&
      device.description(*texture).height == half_height;
    if (fits) {
      continue;
    }
    device.destroy(*texture);
    *texture = {};
    clouds_step = 0;
    bool guide = texture == &cloud_guides[0] || texture == &cloud_guides[1];
    auto made = device.create_texture({
      .format = guide ? Format::rg16_float : Format::rgba16_float,
      .width = half_width,
      .height = half_height,
      .storage = true,
      .name = guide ? "Cloud guide" : "Clouds",
    });
    if (!made) {
      return fail(made.error());
    }
    *texture = *made;
  }
  return {};
}

CloudConstants Renderer::Impl::draw_clouds(
  Frame &frame,
  const Scene &scene,
  Texture depth,
  bool continues,
  Texture sky,
  std::optional<Vec2> shadow_center,
  bool volume,
  u64 frame_data)
{
  auto &desc = scene.clouds;
  auto next = step % 2;
  auto size = device.description(clouds[next]);
  auto top = cloud_top(desc);
  auto altitude = scene.camera.position.y;
  // Around the camera they need a closer look.
  bool among = altitude > desc.bottom && altitude < top;
  CloudConstants constants{
    .target = device.storage(clouds[next]),
    .noise = device.sampled(cloud_noise),
    .steps = among ? 96u : 64u,
    .size = {static_cast<f32>(size.width), static_cast<f32>(size.height)},
    .bottom = desc.bottom,
    .top = top,
    .offset = desc.offset,
    .cover = std::clamp(desc.cover, 0.0f, 1.0f),
    .density = desc.density,
    .scale = std::max(desc.size, 1.0f),
    .guide = device.storage(cloud_guides[next]),
  };
  std::vector<Use> uses{
    {clouds[next], Access::storage},
    {cloud_guides[next], Access::storage},
    {cloud_noise, Access::sampled},
    {depth, Access::sampled},
  };
  if (sky) {
    uses.emplace_back(sky, Access::sampled);
  }
  if (continues && clouds_step + 1 == step) {
    constants.history = device.sampled(clouds[1 - next]);
    constants.last_guide = device.sampled(cloud_guides[1 - next]);
    uses.emplace_back(clouds[1 - next], Access::sampled);
    uses.emplace_back(cloud_guides[1 - next], Access::sampled);
  }
  clouds_step = step;
  auto run = [&](const char *name, Pipeline pipeline, std::vector<Use> used, const CloudConstants &values) {
    auto pass = frame.compute({.name = name, .uses = std::move(used)});
    pass.bind(pipeline);
    pass.uniforms(1, frame_data);
    pass.constants(values);
    pass.dispatch((static_cast<u32>(values.size.x) + 7) / 8, (static_cast<u32>(values.size.y) + 7) / 8);
  };
  run("Clouds", pipelines.clouds, std::move(uses), constants);
  if (volume) {
    auto values = constants;
    values.target = device.storage(cloud_volume);
    values.size = {static_cast<f32>(cloud_volume_width), static_cast<f32>(cloud_volume_height)};
    std::vector<Use> used{{cloud_volume, Access::storage}, {cloud_noise, Access::sampled}};
    if (sky) {
      used.emplace_back(sky, Access::sampled);
    }
    run("Cloud volume", pipelines.cloud_volume, std::move(used), values);
  }
  if (shadow_center) {
    constexpr auto side = static_cast<f32>(cloud_shadow_size);
    auto values = constants;
    values.target = device.storage(cloud_shadow);
    values.steps = 16;
    values.size = {side, side};
    values.center = *shadow_center;
    values.reach = cloud_shadow_reach;
    run(
      "Cloud shadows",
      pipelines.cloud_shadow,
      {{cloud_shadow, Access::storage}, {cloud_noise, Access::sampled}},
      values);
  }
  constants.target = device.sampled(clouds[next]);
  constants.guide = device.sampled(cloud_guides[next]);
  return constants;
}

bool Renderer::Impl::traces() const
{
  return options.ray_traced_light && device.capabilities().inline_ray_tracing;
}

bool Renderer::Impl::uses_rays() const
{
  return (options.ray_traced_light || options.ray_traced_reflections) && device.capabilities().inline_ray_tracing;
}

Result<void> Renderer::Impl::reserve_rays(std::size_t instances)
{
  if (instances > ray_limit || !ray_limit) {
    auto limit = std::max({static_cast<u32>(instances), ray_limit * 2, 256u});
    auto made = device.create_ray_scene(limit, "Scene for rays");
    if (!made) {
      return fail(made.error());
    }
    device.destroy(ray_scene);
    ray_scene = *made;
    ray_limit = limit;
  }
  return {};
}

Result<std::size_t> Renderer::Impl::take_posed(Mesh handle, const MeshObject &mesh, u64 number)
{
  for (std::size_t i = 0; i < posed.size(); ++i) {
    if (posed[i].mesh == handle && posed[i].frame != number) {
      posed[i].frame = number;
      return i;
    }
  }
  auto moved = device.create_buffer({
    .size = u64{mesh.vertices} * sizeof(MorphVertex),
    .stride = sizeof(MorphVertex),
    .storage = true,
    .name = "Posed vertices",
  });
  if (!moved) {
    return fail(moved.error());
  }
  auto rays = device.create_ray_mesh({
    .geometries = {{
      .vertices = *moved,
      .vertex_count = mesh.vertices,
      .vertex_stride = sizeof(MorphVertex),
      .indices = indices,
      .index_count = mesh.gpu.index_count[0],
      .index_offset = u64{mesh.gpu.first_index[0]} * sizeof(u32),
    }},
    .updatable = true,
    .name = "Posed mesh for rays",
  });
  if (!rays) {
    device.destroy(*moved);
    return fail(rays.error());
  }
  posed.push_back({.mesh = handle, .vertices = *moved, .rays = *rays, .frame = number});
  return posed.size() - 1;
}

void Renderer::Impl::pose_meshes(Frame &frame, std::span<const PoseJob> pose_jobs, u64 frame_data)
{
  if (!pose_jobs.empty()) {
    std::vector<Use> uses;
    for (auto &job : pose_jobs) {
      uses.emplace_back(posed[job.place].vertices, Access::storage);
    }
    auto pass = frame.compute({.name = "Pose meshes", .uses = std::move(uses)});
    pass.bind(pipelines.pose);
    pass.uniforms(1, frame_data);
    for (auto &job : pose_jobs) {
      pass.constants(std::array{device.storage(posed[job.place].vertices), job.instance, job.vertices});
      pass.dispatch((job.vertices + 63) / 64);
    }
  }
  // Following is fast, but the farther a pose is from the one that was built, the slower rays get. So build anew now
  // and then, and not all in the same picture.
  constexpr u32 rebuild_after = 64;
  std::vector<RayMesh> fresh;
  std::vector<RayMesh> following;
  for (auto &job : pose_jobs) {
    auto &entry = posed[job.place];
    bool follows = entry.updates && (entry.updates + job.place) % rebuild_after;
    (follows ? following : fresh).push_back(entry.rays);
    ++entry.updates;
  }
  frame.build(fresh);
  frame.update(following);
  constexpr u64 keep = 16;
  std::erase_if(posed, [&](const PosedMesh &entry) {
    bool old = entry.frame + keep < frame.number() || !meshes.find(entry.mesh);
    if (old) {
      device.destroy(entry.rays);
      device.destroy(entry.vertices);
    }
    return old;
  });
}

void Renderer::Impl::build_rays(Frame &frame, std::span<const RayInstance> instances)
{
  // The sizes of new meshes arrive after a few frames.
  std::erase_if(built, [&](const BuiltMesh &mesh) {
    return mesh.frame + 2 * frame_delay < frame.number() || !meshes.find(mesh.mesh);
  });
  std::vector<RayMesh> shrinking;
  for (auto &mesh : built) {
    shrinking.push_back(meshes.find(mesh.mesh)->rays);
  }
  frame.compact(shrinking);
  frame.build(ray_scene, instances);
}

void Renderer::Impl::bounce(
  Frame &frame,
  Texture depth,
  const std::array<Texture, 2> &rooms,
  Texture past,
  bool continues,
  std::span<const Use> more,
  u64 frame_data)
{
  auto next = step % 2;
  auto last = 1 - next;
  auto desc = device.description(bounced[0]);
  BounceConstants constants{
    .target = device.storage(rooms[0]),
    .guide = device.storage(guides[next]),
    .last_guide = device.sampled(guides[last]),
    .size = {static_cast<f32>(desc.width), static_cast<f32>(desc.height)},
  };
  auto run = [&](std::string name, Pipeline pipeline, std::vector<Use> uses) {
    auto pass = frame.compute({.name = std::move(name), .uses = std::move(uses)});
    pass.bind(pipeline);
    pass.uniforms(1, frame_data);
    pass.constants(constants);
    pass.dispatch((desc.width + 7) / 8, (desc.height + 7) / 8);
  };
  std::vector<Use> uses{
    {device.buffer(ray_scene), Access::rays},
    {depth, Access::sampled},
    {rooms[0], Access::storage},
    {guides[next], Access::storage},
  };
  uses.insert(uses.end(), more.begin(), more.end());
  if (past) {
    uses.emplace_back(past, Access::sampled);
  }
  if (continues) {
    uses.emplace_back(guides[last], Access::sampled);
  }
  run("Bounce light", pipelines.bounce, uses);

  constants.source = device.sampled(rooms[0]);
  constants.target = device.storage(bounced[next]);
  constants.guide = device.sampled(guides[next]);
  constants.recent = device.storage(recent[next]);
  uses = {
    {rooms[0], Access::sampled},
    {guides[next], Access::sampled},
    {bounced[next], Access::storage},
    {recent[next], Access::storage},
  };
  if (continues) {
    constants.history = device.sampled(bounced[last]);
    constants.last_recent = device.sampled(recent[last]);
    uses.emplace_back(recent[last], Access::sampled);
    uses.emplace_back(bounced[last], Access::sampled);
    uses.emplace_back(guides[last], Access::sampled);
  }
  run("Gather light", pipelines.gather, uses);

  // The first round reads what was gathered, and the last one ends in the second room.
  auto from = bounced[next];
  for (u32 i = 0; i < 4; ++i) {
    auto to = rooms[i % 2];
    constants.source = device.sampled(from);
    constants.target = device.storage(to);
    constants.step = 1u << i;
    run(
      "Spread light",
      pipelines.spread,
      {{from, Access::sampled}, {guides[next], Access::sampled}, {to, Access::storage}});
    from = to;
  }
}

Result<void> Renderer::Impl::prepare(Frame &frame, EnvironmentObject &environment)
{
  if (environment.ready) {
    return {};
  }
  auto desc = device.description(environment.cube);
  auto levels = desc.mips;
  desc.mips = 0;
  desc.name = "Sharp environment";
  auto made = frame.temporary(desc);
  if (!made) {
    return fail(made.error());
  }
  auto sharp = *made;
  desc = device.description(sharp);

  struct {
    u32 source;
    u32 target;
    u32 size;
    f32 source_size;
    f32 roughness;
  } constants{.source_size = static_cast<f32>(desc.width)};

  auto run = [&](std::string name, Pipeline pipeline, Use source, Texture target, u32 level) {
    Use written{target, Access::storage, {.mip = level, .mips = 1}};
    auto pass = frame.compute({.name = std::move(name), .uses = {source, written}});
    constants.target = device.storage(target, level);
    constants.size = desc.width >> level;
    pass.bind(pipeline);
    pass.constants(constants);
    pass.dispatch((constants.size + 7) / 8, (constants.size + 7) / 8, 6);
  };
  constants.source = device.sampled(environment.picture);
  run("Unroll environment", pipelines.unroll, {environment.picture, Access::sampled}, sharp, 0);
  for (u32 i = 1; i < desc.mips; ++i) {
    TextureRange above{.mip = i - 1, .mips = 1};
    constants.source = device.sampled(sharp, above);
    run("Halve environment", pipelines.halve, {sharp, Access::sampled, above}, sharp, i);
  }
  constants.source = device.sampled(sharp);
  for (u32 i = 0; i < levels; ++i) {
    constants.roughness = static_cast<f32>(i) / static_cast<f32>(levels - 1);
    // Level 0 stays sharp.
    run("Blur environment", i ? pipelines.blur : pipelines.halve, {sharp, Access::sampled}, environment.cube, i);
  }
  frame.release(sharp);
  device.destroy(environment.picture);
  environment.picture = {};
  environment.ready = true;
  return {};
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

bool Renderer::Impl::take_room(MeshObject &mesh)
{
  // Parts that a mesh does not have take no room. What was found goes back if anything else is missing.
  MeshObject found;
  auto take = [](Ranges &ranges, u32 size, u32 &first, u32 &taken) {
    if (!size) {
      return true;
    }
    auto place = ranges.take(size);
    first = place.value_or(0);
    taken = place ? size : 0;
    return place.has_value();
  };
  bool complete = take(vertex_ranges, mesh.vertices, found.gpu.first_vertex, found.vertices) &&
    take(index_ranges, mesh.indices, found.first_index, found.indices) &&
    take(skin_ranges, mesh.skins, found.gpu.first_skin, found.skins) &&
    take(morph_ranges, mesh.morph_vertices, found.gpu.first_morph, found.morph_vertices) &&
    take(meshlet_ranges, mesh.meshlets, found.first_meshlet, found.meshlets);
  if (!complete) {
    give_back(found);
    return false;
  }
  mesh.gpu.first_vertex = found.gpu.first_vertex;
  mesh.first_index = found.first_index;
  mesh.gpu.first_skin = found.gpu.first_skin;
  mesh.gpu.first_morph = found.gpu.first_morph;
  mesh.first_meshlet = found.first_meshlet;
  return true;
}

void Renderer::Impl::give_back(const MeshObject &mesh)
{
  auto give = [](Ranges &ranges, u32 first, u32 size) {
    if (size) {
      ranges.give(first, size);
    }
  };
  give(vertex_ranges, mesh.gpu.first_vertex, mesh.vertices);
  give(index_ranges, mesh.first_index, mesh.indices);
  give(skin_ranges, mesh.gpu.first_skin, mesh.skins);
  give(morph_ranges, mesh.gpu.first_morph, mesh.morph_vertices);
  give(meshlet_ranges, mesh.first_meshlet, mesh.meshlets);
}

void Renderer::Impl::collect_meshes()
{
  std::erase_if(old_meshes, [&](const OldMesh &old) {
    if (old.frame + frame_delay >= frame_number) {
      return false;
    }
    device.destroy(old.mesh.rays);
    give_back(old.mesh);
    return true;
  });
}

void Renderer::Impl::read_detail()
{
  std::erase_if(measured, [&](Readback readback) {
    auto bytes = device.read(readback);
    if (!bytes) {
      return false;
    }
    std::vector<u32> values(bytes->size() / sizeof(u32));
    std::memcpy(values.data(), bytes->data(), values.size() * sizeof(u32));
    detail.resize(std::max(detail.size(), values.size()));
    for (std::size_t i = 0; i < detail.size(); ++i) {
      // Each picture looks at other pixels, so a smaller number only takes over slowly.
      auto now = i < values.size() ? static_cast<f32>(values[i]) : 0;
      detail[i] = detail[i] < 1 ? now : std::max(now, detail[i] * 0.95f);
    }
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
    std::vector<DrawCounts> views(bytes->size() / sizeof(DrawCounts));
    std::memcpy(views.data(), bytes->data(), views.size() * sizeof(DrawCounts));
    auto &first = views[0];
    auto &second = views[entry.last_view];
    stats = {
      .instances = entry.instances,
      .visible = first.instances + second.instances,
      .triangles = first.triangles + second.triangles,
    };
    for (u32 i = 1; i < entry.last_view; ++i) {
      stats.shadow_draws += views[i].instances;
    }
    return true;
  });
}

MaterialObject Renderer::Impl::make_material(const MaterialDesc &desc) const
{
  auto index = [&](Texture texture) {
    return texture ? device.sampled(texture) : no_index;
  };
  GpuMaterial gpu{
    .color = desc.color,
    .emission = desc.emission,
    .roughness = desc.roughness,
    .metalness = desc.metalness,
    .cutoff = desc.cutoff,
    .color_map = index(desc.color_map),
    .surface_map = index(desc.surface_map),
    .normal_map = index(desc.normal_map),
    .emission_map = index(desc.emission_map),
    .height_map = index(desc.height > 0 ? desc.height_map : Texture{}),
    .height = desc.height,
    .coat = std::clamp(desc.clear_coat, 0.0f, 1.0f),
    .coat_roughness = desc.clear_coat_roughness,
    .sheen = desc.sheen,
    .sheen_roughness = desc.sheen_roughness,
  };
  if (desc.surface == Surface::blended) {
    gpu.flags |= blended_flag;
  } else {
    // 71 percent of the light comes out within three times this.
    gpu.scatter = desc.scatter_color * (std::max(desc.scatter_distance, 0.0f) / 3);
  }
  if (desc.surface == Surface::cutout) {
    gpu.flags |= cutout_flag;
  }
  if (desc.two_sided) {
    gpu.flags |= two_sided_flag;
  }
  MaterialObject out{.gpu = gpu, .surface = desc.surface};
  Texture maps[] = {desc.color_map, desc.surface_map, desc.normal_map, desc.emission_map, desc.height_map};
  for (std::size_t i = 0; i < std::size(maps); ++i) {
    if (maps[i] && device.description(maps[i]).sparse) {
      out.streamed[i] = maps[i];
    }
  }
  return out;
}

void Renderer::Impl::draw_instances(
  RenderPass &pass,
  const std::array<Pipeline, 2> &kinds,
  u32 view,
  u32 list,
  const Buckets &buckets,
  u64 frame_data)
{
  pass.uniforms(1, frame_data);
  pass.constants(view);
  pass.indices(indices);
  pass.vertices(0, numbers, sizeof(u32));
  constexpr u64 stride = sizeof(BatchedArguments);
  auto first = buckets.first * stride;
  auto count = list * u64{sizeof(DrawCounts)};
  if (buckets.one_sided && pass.bind(kinds[0])) {
    pass.draw_indexed_batched(arguments, first, buckets.one_sided, counts, count);
  }
  if (buckets.two_sided && pass.bind(kinds[1])) {
    first += buckets.one_sided * stride;
    pass.draw_indexed_batched(arguments, first, buckets.two_sided, counts, count + sizeof(u32));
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
    std::ranges::all_of(
      desc.indices,
      [&](u32 index) {
        return index < desc.vertices.size();
      }) &&
    (desc.skin.empty() || desc.skin.size() == desc.vertices.size()) && desc.morphs.size() % desc.vertices.size() == 0;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }

  MeshObject mesh{.vertices = static_cast<u32>(desc.vertices.size()), .indices = index_count};
  mesh.skins = static_cast<u32>(desc.skin.size());
  mesh.morph_vertices = static_cast<u32>(desc.morphs.size());
  mesh.bounds = mesh_bounds(desc);
  auto indices = desc.indices;
  std::vector<u32> sorted;
  Meshlets meshlets;
  if (impl.options.meshlets && !desc.keep_order) {
    sorted.assign(indices.begin(), indices.end());
    meshlets = build_meshlets(desc.vertices, sorted, levels);
    indices = sorted;
    mesh.meshlets = static_cast<u32>(meshlets.all.size());
  }
  {
    std::scoped_lock lock(impl.mutex);
    if (!impl.take_room(mesh)) {
      return fail(Errc::out_of_memory);
    }
  }
  mesh.gpu.vertex_count = mesh.vertices;
  mesh.gpu.level_count = static_cast<u32>(levels.size());
  for (std::size_t i = 0; i < levels.size(); ++i) {
    mesh.gpu.first_index[i] = mesh.first_index + levels[i].first_index;
    mesh.gpu.index_count[i] = levels[i].index_count;
    mesh.gpu.error[i] = levels[i].error;
    if (mesh.meshlets) {
      mesh.gpu.first_meshlet[i] = mesh.first_meshlet + meshlets.levels[i].first;
      mesh.gpu.meshlet_count[i] = meshlets.levels[i].count;
      mesh.jobs = std::max(mesh.jobs, (meshlets.levels[i].count + meshlet_group - 1) / meshlet_group);
    }
  }
  for (auto &meshlet : meshlets.all) {
    meshlet.first_index += mesh.first_index;
  }
  Result<void> filled;
  auto fill = [&](Buffer buffer, auto elements, u32 first) {
    auto bytes = std::as_bytes(elements);
    if (filled && !bytes.empty()) {
      filled = impl.device.upload(buffer, bytes, u64{first} * (bytes.size() / elements.size()));
    }
  };
  fill(impl.vertices, desc.vertices, mesh.gpu.first_vertex);
  fill(impl.indices, indices, mesh.first_index);
  fill(impl.skins, desc.skin, mesh.gpu.first_skin);
  fill(impl.morphs, desc.morphs, mesh.gpu.first_morph);
  if (mesh.meshlets) {
    fill(impl.meshlets, std::span<const GpuMeshlet>(meshlets.all), mesh.first_meshlet);
  }
  if (filled && impl.uses_rays()) {
    auto rays = impl.device.create_ray_mesh({
      .geometries = {{
        .vertices = impl.vertices,
        .vertex_count = mesh.vertices,
        .vertex_stride = sizeof(Vertex),
        .vertex_offset = u64{mesh.gpu.first_vertex} * sizeof(Vertex),
        .indices = impl.indices,
        .index_count = mesh.gpu.index_count[0],
        .index_offset = u64{mesh.gpu.first_index[0]} * 4,
      }},
      .compactable = true,
      .name = "Mesh for rays",
    });
    if (rays) {
      mesh.rays = *rays;
    } else {
      filled = fail(rays.error());
    }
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
  if (mesh.rays) {
    std::scoped_lock lock(impl.mutex);
    impl.unbuilt.push_back(handle);
  }
  return handle;
}

Result<Environment> Renderer::create_environment(const EnvironmentDesc &desc)
{
  auto &device = impl_->device;
  bool valid = desc.width && desc.height && desc.pixels.size() == std::size_t{desc.width} * desc.height &&
    desc.size >= 16 && desc.size <= 4096;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  std::vector<std::array<f32, 4>> texels;
  texels.reserve(desc.pixels.size());
  for (auto &pixel : desc.pixels) {
    texels.push_back({pixel.x, pixel.y, pixel.z, 1});
  }
  auto picture = device.create_texture({
    .format = Format::rgba32_float,
    .width = desc.width,
    .height = desc.height,
    .name = "Environment picture",
  });
  if (!picture) {
    return fail(picture.error());
  }
  auto size = std::bit_ceil(desc.size);
  auto cube = device.create_texture({
    .kind = TextureKind::cube,
    .format = light_format,
    .width = size,
    .height = size,
    .layers = 6,
    // The blurriest level has 8 texels along each side.
    .mips = static_cast<u32>(std::bit_width(size)) - 3,
    .storage = true,
    .name = "Environment",
  });
  auto filled = cube ? device.upload(*picture, std::as_bytes(std::span(texels))) : fail(cube.error());
  Environment handle;
  if (filled) {
    handle = impl_->environments.add({*picture, *cube, environment_waves(desc.pixels, desc.width, desc.height)});
  }
  if (!handle) {
    device.destroy(*picture);
    device.destroy(cube.value_or(Texture{}));
    return fail(filled ? make_error_code(Errc::out_of_memory) : filled.error());
  }
  return handle;
}

void Renderer::destroy(Environment environment)
{
  EnvironmentObject object;
  if (impl_->environments.remove(environment, object)) {
    impl_->device.destroy(object.picture);
    impl_->device.destroy(object.cube);
  }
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
  auto handle = impl_->materials.add(impl_->make_material(desc));
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  std::scoped_lock lock(impl_->mutex);
  if (handle.index < impl_->detail.size()) {
    impl_->detail[handle.index] = 0;
  }
  return handle;
}

void Renderer::update(Material material, const MaterialDesc &desc)
{
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->materials.find(material);
  require(object, "This material was destroyed or never existed");
  *object = impl_->make_material(desc);
}

void Renderer::destroy(Material material)
{
  MaterialObject object;
  impl_->materials.remove(material, object);
}

f32 Renderer::texels(Material material)
{
  std::scoped_lock lock(impl_->mutex);
  impl_->read_detail();
  bool known = impl_->materials.find(material) && material.index < impl_->detail.size();
  return known ? impl_->detail[material.index] : 0;
}

u64 Renderer::memory(Mesh mesh) const
{
  auto *object = impl_->meshes.find(mesh);
  require(object, "This mesh was destroyed or never existed");
  auto rays = object->rays ? impl_->device.memory(object->rays) : 0;
  return u64{object->vertices} * sizeof(Vertex) + u64{object->indices} * sizeof(u32) +
    u64{object->skins} * sizeof(SkinVertex) + u64{object->morph_vertices} * sizeof(MorphVertex) +
    u64{object->meshlets} * sizeof(GpuMeshlet) + rays;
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
  require(scene.decals.size() <= decal_limit, "A scene has more than 256 decals");
  auto description = device.description(target);
  require(description.format == impl.options.target, "The target has another format than the Renderer was made for");
  auto aspect = static_cast<f32>(description.width) / static_cast<f32>(description.height);
  auto scale = impl.options.antialiasing ? std::clamp(scene.render_scale, 0.25f, 1.0f) : 1.0f;
  // Steps of 8 pixels, so that a changing scale finds its textures again.
  auto scaled = [&](u32 size) {
    return scale < 1 ? std::min(size, (static_cast<u32>(static_cast<f32>(size) * scale) + 7) / 8 * 8) : size;
  };
  auto width = scaled(description.width);
  auto height = scaled(description.height);

  std::vector<GpuMesh> meshes;
  std::vector<GpuMaterial> materials;
  std::vector<Surface> surfaces;
  std::vector<Mesh> unbuilt;
  {
    std::scoped_lock lock(impl.mutex);
    unbuilt.swap(impl.unbuilt);
    impl.frame_number = frame.number();
    impl.collect_meshes();
    impl.read_counts();
    impl.read_detail();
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
      auto &gpu = materials[handle.index];
      gpu = material.gpu;
      u32 *maps[] = {&gpu.color_map, &gpu.surface_map, &gpu.normal_map, &gpu.emission_map, &gpu.height_map};
      for (u32 i = 0; i < std::size(maps); ++i) {
        if (material.streamed[i] && *maps[i] != no_index) {
          *maps[i] = device.sampled(material.streamed[i]);
        }
      }
      surfaces[handle.index] = material.surface;
    });
  }

  // Blended instances come last, from far to near. The GPU picks among the others.
  std::vector<GpuInstance> instances;

  struct Blended {
    f32 distance = 0;
    GpuInstance gpu;
    const Instance *source = nullptr;
  };

  std::vector<Blended> blended;
  std::vector<Transform> joints;
  std::vector<f32> morph_weights;
  std::vector<RayInstance> rays;
  std::vector<PoseJob> pose_jobs;
  /// What shaders read when a ray hits something.
  std::vector<Use> ray_uses;
  instances.reserve(scene.instances.size());
  u32 two_sided = 0;
  /// Jobs for all meshlets of what shows one side, and of what shows both.
  std::array<u64, 2> looks{};
  bool skin = false;
  /// Let rays hit an instance, which is about to join the others.
  auto add_ray = [&](GpuInstance &out, const Instance &instance) -> Result<void> {
    auto *mesh = impl.meshes.find(instance.mesh);
    if (!mesh->rays) {
      return {};
    }
    auto flags = materials[out.material].flags;
    RayInstance hit{
      .mesh = mesh->rays,
      .transform = instance.transform,
      .id = static_cast<u32>(instances.size()),
      .mask = flags & blended_flag ? see_through_mask : solid_mask,
      .two_sided = true,
      .ask_shaders = (flags & (cutout_flag | blended_flag)) != 0,
    };
    if (out.joints != no_index || out.morph_count) {
      auto place = impl.take_posed(instance.mesh, *mesh, frame.number());
      if (!place) {
        return fail(place.error());
      }
      auto &entry = impl.posed[*place];
      hit.mesh = entry.rays;
      out.posed = device.sampled(entry.vertices);
      ray_uses.emplace_back(entry.vertices, Access::sampled);
      pose_jobs.push_back({.instance = hit.id, .vertices = mesh->vertices, .place = *place});
    }
    rays.push_back(hit);
    return {};
  };
  for (auto &instance : scene.instances) {
    auto *mesh = impl.meshes.find(instance.mesh);
    bool exists = mesh && impl.materials.find(instance.material) && instance.mesh.index < meshes.size() &&
      instance.material.index < materials.size();
    require(exists, "An instance names a mesh or material that was destroyed or never existed");
    bool posed = !instance.joints.empty() && mesh->skins;
    require(!posed || instance.joints.size() >= mesh->bounds.joints.size(), "An instance has too few joints");
    bool same = instance.last_joints.empty() || instance.last_joints.size() == instance.joints.size();
    require(same, "An instance has another number of joints than in the last picture");
    auto bounds = posed_bounds(mesh->bounds, instance);
    GpuInstance out{
      .transform = instance.transform,
      .last_transform = instance.last_transform.value_or(instance.transform),
      .mesh = instance.mesh.index,
      .material = instance.material.index,
      .center = bounds.center,
      .radius = bounds.radius,
      .joints = no_index,
      .last_joints = no_index,
      .morph_weights = no_index,
      .morph_count = static_cast<u32>(std::min(mesh->bounds.morphs.size(), instance.morph_weights.size())),
      .posed = no_index,
    };
    if (posed) {
      out.joints = static_cast<u32>(joints.size());
      out.last_joints = out.joints;
      joints.insert(joints.end(), instance.joints.begin(), instance.joints.end());
      if (!instance.last_joints.empty()) {
        out.last_joints = static_cast<u32>(joints.size());
        joints.insert(joints.end(), instance.last_joints.begin(), instance.last_joints.end());
      }
    }
    if (out.morph_count) {
      out.morph_weights = static_cast<u32>(morph_weights.size());
      auto used = instance.morph_weights.first(out.morph_count);
      morph_weights.insert(morph_weights.end(), used.begin(), used.end());
    }
    if (surfaces[out.material] == Surface::blended) {
      auto distance = length(apply(instance.transform, bounds.center) - scene.camera.position);
      blended.push_back({distance, out, &instance});
      continue;
    }
    if (auto added = add_ray(out, instance); !added) {
      return added;
    }
    skin = skin || materials[out.material].scatter != Vec3{};
    bool both = materials[out.material].flags != 0;
    two_sided += both;
    if (!posed && !out.morph_count) {
      looks[both] += mesh->jobs;
    }
    instances.push_back(out);
  }
  auto count = static_cast<u32>(instances.size());
  std::ranges::stable_sort(blended, std::ranges::greater{}, [](const auto &entry) {
    return entry.distance;
  });
  for (auto &entry : blended) {
    if (auto added = add_ray(entry.gpu, *entry.source); !added) {
      return added;
    }
    instances.push_back(entry.gpu);
  }

  std::vector<GpuLight> lights;
  std::vector<CameraView> light_views;
  std::vector<Vec4> light_eyes;
  for (auto &light : scene.lights) {
    bool spot = light.outer_angle > 0;
    auto outer = std::cos(light.outer_angle);
    auto first_view = static_cast<u32>(light_views.size());
    bool shadowed = light.shadows && count && first_view + (spot ? 1 : 6) <= impl.options.light_shadows;
    if (shadowed) {
      add_light_views(light, impl.options.light_shadow_size, light_views);
      light_eyes.resize(light_views.size(), {light.position.x, light.position.y, light.position.z, 1});
    }
    lights.push_back({
      .position = light.position,
      .range = light.range,
      .color = light.color * light.intensity,
      .cos_outer = spot ? outer : -2,
      .direction = normalize(light.direction),
      .cos_inner = spot ? std::max(std::cos(light.inner_angle), outer + 1e-4f) : -1,
      .shadow = shadowed ? first_view : no_index,
      .point_light = !spot,
    });
  }
  std::vector<GpuDecal> decals;
  for (auto &decal : scene.decals) {
    auto &m = decal.transform;
    Vec3 x{m[0], m[4], m[8]};
    Vec3 y{m[1], m[5], m[9]};
    Vec3 z{m[2], m[6], m[10]};
    Vec3 center{m[3], m[7], m[11]};
    auto volume = dot(x, cross(y, z));
    if (volume == 0) {
      continue;
    }
    auto a = cross(y, z) * (1 / volume);
    auto b = cross(z, x) * (1 / volume);
    auto c = cross(x, y) * (1 / volume);
    decals.push_back({
      .inverse = {a.x, a.y, a.z, -dot(a, center), b.x, b.y, b.z, -dot(b, center), c.x, c.y, c.z, -dot(c, center)},
      .color = decal.color,
      .center = center,
      .radius = length(x) + length(y) + length(z),
      .from = normalize(z),
      .color_map = decal.color_map ? device.sampled(decal.color_map) : no_index,
      .roughness = decal.roughness,
      .metalness = decal.metalness,
    });
  }
  std::vector<GpuParticle> particles;
  for (auto &particle : scene.particles) {
    particles.push_back({
      .position = particle.position,
      .size = particle.size,
      .color = particle.color,
      .turn = particle.rotation,
      .glow = std::clamp(particle.glow, 0.0f, 1.0f),
      .map = particle.map ? device.sampled(particle.map) : no_index,
      .softness = particle.softness,
    });
  }
  auto ahead = rotate(scene.camera.rotation, {0, 0, -1});
  std::ranges::sort(particles, std::ranges::greater{}, [&](const GpuParticle &particle) {
    return dot(particle.position - scene.camera.position, ahead);
  });
  std::vector<GpuEmitter> emitters;
  for (auto &emitter : scene.emitters) {
    require(emitter.rate >= 0 && emitter.life >= 0, "An emitter has a negative rate or life");
    if (emitter.rate <= 0 || emitter.life <= 0 || emitter.time < 0) {
      continue;
    }
    // The newest particle, how old it is, and the older ones that may still be there.
    auto rate = static_cast<f64>(emitter.rate);
    auto newest = std::floor(emitter.time * rate);
    if (emitter.duration > 0) {
      newest = std::min(newest, std::ceil(emitter.duration * rate) - 1);
    }
    auto age = emitter.time - newest / rate;
    auto count_now = std::min({std::ceil(emitter.life * rate), newest + 1, 1e6});
    if (age >= emitter.life) {
      continue;
    }
    emitters.push_back({
      .position = emitter.position,
      .radius = emitter.radius,
      .velocity = emitter.velocity,
      .spread = emitter.spread,
      .direction = emitter.direction,
      .speed = emitter.speed,
      .acceleration = emitter.acceleration,
      .drag = emitter.drag,
      .wind = emitter.wind,
      .variety = std::clamp(emitter.variety, 0.0f, 1.0f),
      .start_color = emitter.start_color,
      .end_color = emitter.end_color,
      .start_size = emitter.start_size,
      .end_size = emitter.end_size,
      .rate = emitter.rate,
      .life = emitter.life,
      .first = static_cast<u32>(static_cast<u64>(newest + 1 - count_now)),
      .first_age = static_cast<f32>(age + (count_now - 1) / rate),
      .count = static_cast<u32>(count_now),
      .seed = emitter.seed,
      .spin = emitter.spin,
      .glow = std::clamp(emitter.glow, 0.0f, 1.0f),
      .softness = emitter.softness,
      .map = emitter.map ? device.sampled(emitter.map) : no_index,
    });
  }
  std::ranges::sort(emitters, std::ranges::greater{}, [&](const GpuEmitter &emitter) {
    return dot(emitter.position - scene.camera.position, ahead);
  });
  auto last_view = sun_views + static_cast<u32>(light_views.size());
  // The second look takes up what is left of each job of the first one, and may add as many of its own.
  auto job_limit = static_cast<u32>(std::min<u64>(looks[0] + looks[1], impl.options.meshlet_limit / meshlet_group));
  auto view_draws = [&](u32 whole, u64 needed, u32 room) {
    return whole + static_cast<u32>(std::min<u64>(needed, room)) * job_draws;
  };
  auto one_view = view_draws(count - two_sided, looks[0], job_limit) + view_draws(two_sided, looks[1], job_limit);
  auto buckets = [&](u32 view) {
    auto room = view == last_view ? job_limit * 2 : job_limit;
    return Buckets{
      view * one_view,
      view_draws(count - two_sided, looks[0], room),
      view_draws(two_sided, looks[1], room),
    };
  };
  auto final_bucket = buckets(last_view);
  auto draw_limit = final_bucket.first + final_bucket.one_sided + final_bucket.two_sided;
  if (auto reserved = impl.reserve_numbers(static_cast<u32>(instances.size())); !reserved) {
    return reserved;
  }
  if (auto reserved = impl.reserve_arguments(count, draw_limit, job_limit * (last_view + 1)); !reserved) {
    return reserved;
  }

  if (auto remembered = impl.remember_size(description.width, description.height); !remembered) {
    return remembered;
  }
  auto camera = camera_view(scene.camera, aspect);
  bool continues = impl.has_history && !scene.cut;
  auto target_size = Vec2{static_cast<f32>(width), static_cast<f32>(height)};
  auto output_size = Vec2{static_cast<f32>(description.width), static_cast<f32>(description.height)};
  ++impl.step;
  Vec2 jitter;
  if (impl.options.antialiasing) {
    // Every finished pixel needs about eight samples, and a smaller picture has fewer of them.
    auto pixels = output_size.x * output_size.y / (target_size.x * target_size.y);
    auto place = impl.step % static_cast<u32>(std::ceil(8 * pixels)) + 1;
    jitter = {(halton(place, 2) * 2 - 1) / target_size.x, (halton(place, 3) * 2 - 1) / target_size.y};
  }
  bool traces = impl.traces() && count;
  bool uses_rays = impl.uses_rays() && !rays.empty();
  std::array<Texture, 2> rooms;
  for (auto &room : rooms) {
    if (traces) {
      auto made = frame.temporary(impl.device.description(impl.bounced[0]));
      if (!made) {
        return fail(made.error());
      }
      room = *made;
    }
  }
  std::vector<RayMesh> new_meshes;
  for (auto mesh : unbuilt) {
    if (auto *object = impl.meshes.find(mesh)) {
      new_meshes.push_back(object->rays);
      impl.built.push_back({mesh, frame.number()});
    }
  }
  frame.build(new_meshes);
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
  auto depth = frame.temporary({.format = depth_format, .width = width, .height = height, .name = "Depth"});
  if (!depth) {
    return fail(depth.error());
  }
  EnvironmentObject *environment = nullptr;
  if (scene.sky.environment) {
    environment = impl.environments.find(scene.sky.environment);
    require(environment, "A sky names an environment that was destroyed or never existed");
    if (auto prepared = impl.prepare(frame, *environment); !prepared) {
      return prepared;
    }
  }
  bool cloudy = scene.clouds.cover > 0;
  bool cloud_volume = cloudy && (!blended.empty() || !particles.empty() || !emitters.empty());
  if (cloudy) {
    if (auto prepared = impl.prepare_clouds(frame, description.width, description.height); !prepared) {
      return prepared;
    }
  }
  auto past = impl.history[impl.step % 2];
  // Whether the last picture is there to look things up in.
  bool looks_back = continues && impl.options.antialiasing;
  bool reflects = looks_back && impl.options.screen_reflections;
  if (uses_rays) {
    if (auto ready = impl.reserve_rays(rays.size()); !ready) {
      return ready;
    }
  }
  auto sun = normalize(scene.sun.direction);
  std::optional<Vec2> cloud_center;
  if (cloudy && scene.clouds.shadows > 0 && sun.y > 0) {
    // Where the sun shines at the camera from. Whole texels keep the edges of shadows still when the camera moves.
    auto eye_position = scene.camera.position;
    auto up = std::clamp(scene.clouds.bottom - eye_position.y, scene.clouds.bottom - cloud_top(scene.clouds), 1e6f);
    auto way = up / std::max(sun.y, 0.05f);
    constexpr auto texel = 2 * cloud_shadow_reach / cloud_shadow_size;
    cloud_center = {
      std::round((eye_position.x + sun.x * way) / texel) * texel,
      std::round((eye_position.z + sun.z * way) / texel) * texel,
    };
    ray_uses.emplace_back(impl.cloud_shadow, Access::sampled);
  }
  auto cascades = sun_cascades(scene.camera, aspect, scene.sun, impl.options.shadow_size);
  bool shadows = scene.sun.shadows && count;
  auto listed = [&]<class T>(const std::vector<T> &elements) {
    return elements.empty() ? no_index : frame.structured(std::span<const T>(elements));
  };
  std::vector<Matrix> light_matrices;
  for (auto &view : light_views) {
    light_matrices.push_back(view.view_projection);
  }
  auto material_count = static_cast<u32>(materials.size());
  bool measures = impl.options.measure_detail && material_count;
  if (measures) {
    if (auto reserved = impl.reserve_detail(material_count); !reserved) {
      return reserved;
    }
    auto pass = frame.copy({.name = "Reset detail", .uses = {{impl.detail_buffer, Access::copy_destination}}});
    std::vector<u32> nothing(material_count);
    pass.write(impl.detail_buffer, std::as_bytes(std::span(nothing)));
  }
  FrameData data{
    .view_projection = camera.view_projection,
    .view = camera.view,
    .camera = scene.camera.position,
    .exposure = scene.exposure,
    .sun_direction = sun,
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
    .light_views = listed(light_matrices),
    .light_shadow_map = light_views.empty() ? no_index : device.sampled(impl.light_shadow_map),
    .fog_color = scene.fog.color,
    .fog_density = scene.fog.density,
    .fog_falloff = std::max(scene.fog.falloff, 1e-5f),
    .fog_sun = scene.fog.sun,
    .skins = device.sampled(impl.skins),
    .morphs = device.sampled(impl.morphs),
    .joints = listed(joints),
    .morph_weights = listed(morph_weights),
    .hdr = static_cast<u32>(impl.options.color_space),
    .paper_nits = impl.options.paper_nits,
    .maximum_nits = std::max(impl.options.maximum_nits, impl.options.paper_nits),
    .decals = listed(decals),
    .decal_count = static_cast<u32>(decals.size()),
    .mip_bias = std::log2(target_size.y / output_size.y),
    .output_size = output_size,
    .environment = environment ? device.sampled(environment->cube) : no_index,
    .environment_levels = environment ? static_cast<f32>(device.description(environment->cube).mips) : 0,
    .environment_turn = {std::cos(scene.sky.environment_turn), std::sin(scene.sky.environment_turn)},
    .environment_strength = scene.sky.environment_strength,
    .last_light = looks_back ? device.sampled(past) : no_index,
    .scene_depth = device.sampled(*depth),
    .bounced = traces ? device.sampled(rooms[1]) : no_index,
    .bounce_guide = traces ? device.sampled(impl.guides[impl.step % 2]) : no_index,
    .indices = device.sampled(impl.indices),
    .ray_scene = uses_rays ? device.sampled(impl.ray_scene) : no_index,
    .last_guide = traces && continues ? device.sampled(impl.guides[1 - impl.step % 2]) : no_index,
    .mirrors = reflects,
    .clouds = cloud_volume ? device.sampled(impl.cloud_volume) : no_index,
    .detail = measures ? device.storage(impl.detail_buffer) : no_index,
    .cloud_shadow = cloud_center ? device.sampled(impl.cloud_shadow) : no_index,
    .cloud_center = cloud_center.value_or(Vec2{}),
    .cloud_reach = cloud_shadow_reach,
    .cloud_bottom = scene.clouds.bottom,
    .cloud_darkness = std::clamp(scene.clouds.shadows, 0.0f, 1.0f),
    .cloud_top = cloud_top(scene.clouds),
    .environment_waves = environment ? environment->waves : decltype(EnvironmentObject::waves){},
  };
  impl.last_view_projection = camera.view_projection;
  impl.has_history = true;
  for (u32 i = 0; i < cascade_count; ++i) {
    data.cascades[i] = cascades[i].matrix;
    data.cascade_texels[i] = cascades[i].texel;
    data.cascade_ends[i] = cascades[i].end;
  }
  auto frame_data = frame.uniforms(data);
  if (uses_rays) {
    impl.pose_meshes(frame, pose_jobs, frame_data);
    impl.build_rays(frame, rays);
  }

  // The jobs of one view may become draws of another.
  auto constants_for = [&](u32 view, u32 job_view, bool writes) {
    auto places = buckets(view);
    return CullConstants{
      .count = count,
      .arguments = device.storage(impl.arguments),
      .counts = device.storage(impl.counts),
      .view = view,
      .first_argument = places.first,
      .first_two_sided = places.one_sided,
      .meshlets = job_limit ? device.sampled(impl.meshlets) : no_index,
      .jobs = job_limit ? device.storage(impl.jobs) : no_index,
      .first_job = job_view * job_limit,
      .job_limit = job_limit,
      .dispatches = writes ? device.storage(impl.dispatches) : no_index,
    };
  };
  auto set = [&](ComputePass &pass, CullView settings) {
    settings.level_scale = camera.projection.y * static_cast<f32>(height) / 2 / impl.options.level_error;
    settings.pyramid_size = {static_cast<f32>(impl.pyramid_desc.width), static_cast<f32>(impl.pyramid_desc.height)};
    pass.uniforms(2, settings);
  };
  auto cull = [&](ComputePass &pass, u32 view, const CullView &settings) {
    set(pass, settings);
    pass.constants(constants_for(view, view, true));
    pass.dispatch((count + 63) / 64);
  };
  auto divide = [&](ComputePass &pass, u32 view, u32 job_view, const CullView &settings) {
    set(pass, settings);
    pass.constants(constants_for(view, job_view, false));
    pass.dispatch_indirect(impl.dispatches, job_view * sizeof(DispatchArguments));
  };
  auto eye = scene.camera.position;
  if (count) {
    {
      auto pass = frame.copy({
        .name = "Reset draws",
        .uses = {{impl.counts, Access::copy_destination}, {impl.dispatches, Access::copy_destination}},
      });
      std::vector<DrawCounts> no_draws(impl.view_limit());
      std::vector<DispatchArguments> no_dispatches(impl.view_limit());
      pass.write(impl.counts, std::as_bytes(std::span(no_draws)));
      pass.write(impl.dispatches, std::as_bytes(std::span(no_dispatches)));
    }
    std::vector<CullView> views{{
      .planes = camera.planes,
      .mode = 1,
      .pyramid = continues ? device.sampled(impl.pyramid) : no_index,
      .hidden = device.storage(impl.hidden),
      .pyramid_view = impl.last_camera.view,
      .eye = {eye.x, eye.y, eye.z, 1},
      .pyramid_projection = impl.last_camera.projection,
      .pyramid_near = impl.last_near,
    }};
    for (auto &cascade : cascades) {
      views.push_back({.planes = cascade.planes, .eye = {sun.x, sun.y, sun.z, 0}});
    }
    for (std::size_t i = 0; i < light_views.size(); ++i) {
      views.push_back({.planes = light_views[i].planes, .eye = light_eyes[i]});
    }
    auto for_each_view = [&](auto &&look) {
      for (u32 i = 0; i < views.size(); ++i) {
        if (shadows || i == 0 || i >= sun_views) {
          look(i, views[i]);
        }
      }
    };
    std::vector<Use> uses{{impl.arguments, Access::storage}, {impl.counts, Access::storage}};
    if (continues) {
      uses.emplace_back(impl.pyramid, Access::sampled);
    }
    if (job_limit) {
      uses.emplace_back(impl.jobs, Access::storage);
    }
    auto cull_uses = uses;
    cull_uses.emplace_back(impl.hidden, Access::storage);
    cull_uses.emplace_back(impl.dispatches, Access::storage);
    {
      auto pass = frame.compute({.name = "Cull", .uses = cull_uses});
      pass.bind(impl.pipelines.cull);
      pass.uniforms(1, frame_data);
      for_each_view([&](u32 view, const CullView &settings) {
        cull(pass, view, settings);
      });
    }
    if (job_limit) {
      uses.emplace_back(impl.dispatches, Access::indirect);
      auto pass = frame.compute({.name = "Cull meshlets", .uses = uses});
      pass.bind(impl.pipelines.meshlets);
      pass.uniforms(1, frame_data);
      for_each_view([&](u32 view, const CullView &settings) {
        divide(pass, view, view, settings);
      });
    }
  }
  if (!lights.empty() || !decals.empty()) {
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
    impl.draw_instances(pass, impl.pipelines.shadow, i + 1, i + 1, buckets(i + 1), frame_data);
  }

  for (u32 i = 0; i < light_views.size(); ++i) {
    auto view = sun_views + i;
    auto pass = frame.render({
      .name = "Light shadow",
      .depth = {.texture = impl.light_shadow_map, .layer = i},
      .uses = draws,
    });
    impl.draw_instances(pass, impl.pipelines.shadow, view, view, buckets(view), frame_data);
  }

  auto light = frame.temporary(
    {.format = light_format, .width = width, .height = height, .target = true, .name = "Light"});
  auto motion = frame.temporary(
    {.format = motion_format, .width = width, .height = height, .target = true, .name = "Motion"});
  for (auto *made : {&light, &motion}) {
    if (!*made) {
      return fail(made->error());
    }
  }
  {
    auto pass = frame.render({.name = "Depth", .depth = {.texture = *depth}, .uses = draws});
    if (count) {
      impl.draw_instances(pass, impl.pipelines.depth, 0, 0, buckets(0), frame_data);
    }
  }
  if (count) {
    // What was hidden in the last picture may have come into view since, so this looks again.
    impl.build_pyramid(frame, *depth);
    CullView again{
      .planes = camera.planes,
      .mode = 2,
      .pyramid = device.sampled(impl.pyramid),
      .hidden = device.sampled(impl.hidden),
      .pyramid_view = camera.view,
      .eye = {eye.x, eye.y, eye.z, 1},
      .pyramid_projection = camera.projection,
      .pyramid_near = scene.camera.near_distance,
    };
    std::vector<Use> uses{
      {impl.arguments, Access::storage},
      {impl.counts, Access::storage},
      {impl.pyramid, Access::sampled},
    };
    if (job_limit) {
      uses.emplace_back(impl.jobs, Access::storage);
    }
    auto cull_uses = uses;
    cull_uses.emplace_back(impl.hidden, Access::sampled);
    cull_uses.emplace_back(impl.dispatches, Access::storage);
    {
      auto pass = frame.compute({.name = "Cull again", .uses = cull_uses});
      pass.bind(impl.pipelines.cull);
      pass.uniforms(1, frame_data);
      cull(pass, last_view, again);
    }
    if (job_limit) {
      uses.emplace_back(impl.dispatches, Access::indirect);
      auto pass = frame.compute({.name = "Cull meshlets again", .uses = uses});
      pass.bind(impl.pipelines.meshlets);
      pass.uniforms(1, frame_data);
      divide(pass, last_view, 0, again);
      divide(pass, last_view, last_view, again);
    }
    auto pass = frame.render({
      .name = "Depth again",
      .depth = {.texture = *depth, .load = Load::load},
      .uses = draws,
    });
    impl.draw_instances(pass, impl.pipelines.depth, 0, last_view, buckets(last_view), frame_data);
  }
  CloudConstants cloud_cover;
  if (cloudy) {
    cloud_cover = impl.draw_clouds(
      frame,
      scene,
      *depth,
      continues,
      environment ? environment->cube : Texture{},
      cloud_center,
      cloud_volume,
      frame_data);
  }
  if (traces) {
    impl.bounce(frame, *depth, rooms, looks_back ? past : Texture{}, continues, ray_uses, frame_data);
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
  Result<Texture> inside = Texture{};
  Result<Texture> skins = Texture{};
  if (skin) {
    TextureDesc desc{.format = light_format, .width = width, .height = height, .target = true, .name = "Light in skin"};
    inside = frame.temporary(desc);
    desc.format = skin_format;
    desc.name = "Skin";
    skins = frame.temporary(desc);
    if (!inside || !skins) {
      return fail(inside ? skins.error() : inside.error());
    }
  }
  {
    auto uses = draws;
    if (*occlusion) {
      uses.emplace_back(*occlusion, Access::sampled);
    }
    if (shadows) {
      uses.emplace_back(impl.shadow_map, Access::sampled);
    }
    if (cloudy) {
      uses.emplace_back(impl.clouds[impl.step % 2], Access::sampled);
      uses.emplace_back(impl.cloud_guides[impl.step % 2], Access::sampled);
    }
    if (cloud_volume) {
      uses.emplace_back(impl.cloud_volume, Access::sampled);
    }
    if (!particles.empty() || !emitters.empty() || reflects || cloudy || skin) {
      uses.emplace_back(*depth, Access::sampled);
    }
    bool ray_mirrors = uses_rays && impl.options.ray_traced_reflections;
    if (reflects || (ray_mirrors && looks_back)) {
      uses.emplace_back(past, Access::sampled);
    }
    if (ray_mirrors) {
      uses.emplace_back(device.buffer(impl.ray_scene), Access::rays);
      uses.insert(uses.end(), ray_uses.begin(), ray_uses.end());
    } else if (cloud_center) {
      uses.emplace_back(impl.cloud_shadow, Access::sampled);
    }
    if (ray_mirrors && traces && continues) {
      uses.emplace_back(impl.guides[1 - impl.step % 2], Access::sampled);
    }
    if (traces) {
      uses.emplace_back(rooms[1], Access::sampled);
      uses.emplace_back(impl.guides[impl.step % 2], Access::sampled);
    }
    if (environment) {
      uses.emplace_back(environment->cube, Access::sampled);
    }
    if (!light_views.empty()) {
      uses.emplace_back(impl.light_shadow_map, Access::sampled);
    }
    if (!lights.empty() || !decals.empty()) {
      uses.emplace_back(impl.clusters, Access::sampled);
    }
    if (measures) {
      uses.emplace_back(impl.detail_buffer, Access::storage);
    }
    auto begin = [&](const char *name, Load load, std::vector<ColorTarget> more = {}) {
      std::vector<ColorTarget> colors{{.texture = *light, .load = load}, {.texture = *motion, .load = load}};
      colors.insert(colors.end(), more.begin(), more.end());
      auto pass = frame.render({
        .name = name,
        .colors = std::move(colors),
        .depth = {.texture = *depth, .load = Load::load, .read_only = true},
        .uses = uses,
      });
      pass.uniforms(1, frame_data);
      return pass;
    };
    auto draw_solid = [&](RenderPass &pass, const std::array<Pipeline, 2> &kinds) {
      impl.draw_instances(pass, kinds, 0, 0, buckets(0), frame_data);
      impl.draw_instances(pass, kinds, 0, last_view, buckets(last_view), frame_data);
    };
    // The sky covers every pixel that no surface does.
    auto pass = begin("Surfaces", Load::discard);
    if (pass.bind(impl.pipelines.sky)) {
      pass.draw(3);
    }
    if (skin) {
      // Light that gets into skin goes to pictures of its own first.
      pass.end();
      pass = begin("Surfaces with skin", Load::load, {{.texture = *inside}, {.texture = *skins}});
      draw_solid(pass, impl.pipelines.surface_skin);
      pass.end();
      uses.emplace_back(*inside, Access::sampled);
      uses.emplace_back(*skins, Access::sampled);
      pass = begin("Skin and blended surfaces", Load::load);
      if (pass.bind(impl.pipelines.scatter)) {
        pass.constants(std::array<u32, 2>{device.sampled(*inside), device.sampled(*skins)});
        pass.draw(3);
      }
    } else if (count) {
      draw_solid(pass, impl.pipelines.surface);
    }
    if (cloudy && pass.bind(impl.pipelines.cloud_cover)) {
      pass.constants(cloud_cover);
      pass.draw(3);
    }
    pass.constants(0u);
    pass.indices(impl.indices);
    pass.vertices(0, impl.numbers, sizeof(u32));
    for (u32 i = count; i < instances.size(); ++i) {
      auto &mesh = meshes[instances[i].mesh];
      bool both = materials[instances[i].material].flags & two_sided_flag;
      if (pass.bind(both ? impl.pipelines.blended_two_sided : impl.pipelines.blended)) {
        pass.draw_indexed(mesh.index_count[0], 1, mesh.first_index[0], 0, i);
      }
    }
    if (!particles.empty() && pass.bind(impl.pipelines.particles)) {
      pass.constants(std::array<u32, 2>{listed(particles), device.sampled(*depth)});
      pass.draw(static_cast<u32>(particles.size()) * 6);
    }
    if (!emitters.empty() && pass.bind(impl.pipelines.emitters)) {
      auto listed_emitters = listed(emitters);
      for (u32 i = 0; i < emitters.size(); ++i) {
        pass.constants(std::array<u32, 3>{listed_emitters, device.sampled(*depth), i});
        pass.draw(emitters[i].count * 6);
      }
    }
  }
  auto finished = *light;
  Vec2 moved{jitter.x * 0.5f * target_size.x, jitter.y * -0.5f * target_size.y};
  if (impl.options.antialiasing) {
    finished = impl.history[(impl.step + 1) % 2];
    std::vector<Use> uses{
      {*light, Access::sampled},
      {*motion, Access::sampled},
      {*depth, Access::sampled},
      {finished, Access::storage},
    };
    if (auto &upscaler = impl.options.upscaler) {
      auto pass = frame.compute({.name = "Upscale", .uses = uses});
      upscaler.record(
        upscaler.context,
        pass,
        {
          .light = *light,
          .depth = *depth,
          .motion = *motion,
          .output = finished,
          .width = width,
          .height = height,
          .output_width = description.width,
          .output_height = description.height,
          .jitter = moved,
          .exposure = impl.options.automatic_exposure ? 0 : scene.exposure,
          .near_distance = scene.camera.near_distance,
          .field_of_view = scene.camera.field_of_view,
          .seconds = scene.seconds,
          .reset = !continues,
        });
    } else {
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
          .size = output_size,
        },
        frame_data);
    }
  }
  if (impl.options.automatic_exposure) {
    impl.effect(
      frame,
      "Histogram",
      impl.pipelines.histogram,
      {{finished, Access::sampled}, {impl.histogram, Access::storage}},
      {.source = device.sampled(finished), .target = device.storage(impl.histogram), .size = output_size},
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
  if (auto &generator = impl.options.frame_generator) {
    std::vector<Use> uses{{*depth, Access::sampled}, {*motion, Access::sampled}};
    auto pass = frame.compute({.name = "Frame generation", .uses = uses});
    generator.record(
      generator.context,
      pass,
      {
        .depth = *depth,
        .motion = *motion,
        .width = width,
        .height = height,
        .output_width = description.width,
        .output_height = description.height,
        .jitter = moved,
        .position = scene.camera.position,
        .rotation = scene.camera.rotation,
        .near_distance = scene.camera.near_distance,
        .field_of_view = scene.camera.field_of_view,
        .seconds = scene.seconds,
        .reset = !continues,
      });
  }
  for (auto texture : {*bloom, *occlusion, *rough_occlusion, *motion, *inside, *skins, rooms[0], rooms[1]}) {
    if (texture) {
      frame.release(texture);
    }
  }
  frame.release(*light);
  frame.release(*depth);
  if (count) {
    auto readback = frame.read_back(impl.counts);
    std::scoped_lock lock(impl.mutex);
    impl.counted.push_back({readback, count, last_view});
  }
  if (measures) {
    auto readback = frame.read_back(impl.detail_buffer);
    std::scoped_lock lock(impl.mutex);
    impl.measured.push_back(readback);
  }
  impl.last_camera = camera;
  impl.last_near = scene.camera.near_distance;
  return {};
}

} // namespace dazzle
