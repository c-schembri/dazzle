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
#include <FindCS.h>
#include <FogLightCS.h>
#include <FogSumCS.h>
#include <ArrangeCS.h>
#include <SortCS.h>
#include <GrowCS.h>
#include <HistogramCS.h>
#include <OcclusionCS.h>
#include <PickCS.h>
#include <ParticlePS.h>
#include <EmitterVS.h>
#include <CloudNoiseCS.h>
#include <CloudsCS.h>
#include <CloudShadowCS.h>
#include <CloudsPS.h>
#include <CloudVolumeCS.h>
#include <ParticleVS.h>
#include <ProbeCS.h>
#include <ProbeDistanceCS.h>
#include <ProbeFollowCS.h>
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
#include <WavesCS.h>
#include <BounceCS.h>
#include <GatherCS.h>
#include <SpreadCS.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <dazzle/log.hpp>
#include <format>
#include <numeric>
#include <tuple>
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
  /// In steps of 4 bytes.
  u32 first_extra = 0;
  u32 extras = 0;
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
  SurfaceShader shader;
  std::vector<std::byte> constants;
};

struct ModelObject {
  std::vector<ModelPart> parts;
  f32 fade = 0;
};

struct InstanceSetObject {
  Buffer buffer;
  /// Whether the renderer made it.
  bool own = false;
  Buffer count_buffer;
  u32 count_place = 0;
  u32 capacity = 0;
  u32 count = 0;

  /// What the next draw() has to copy.
  struct Change {
    u32 first = 0;
    u32 count = 0;
  };

  std::vector<Change> changes;
  /// What all of them write, one after another.
  std::vector<SetInstance> changed;
};

/// One pipeline for each way to find out where things are: one-sided, two-sided with holes, one-sided with holes, for
/// things that fade, and two-sided. Only those with holes need a pixel shader, and without one the card is much faster.
constexpr u32 draw_kinds = 4;
using DrawPipelines = std::array<Pipeline, draw_kinds>;

u32 draw_kind(u32 flags)
{
  return flags & cutout_flag ? 1 : flags & two_sided_flag ? 3 : 0;
}

/// What draws the surfaces of one shader. Where it says two, those are one-sided and two-sided.
struct SurfacePipelines {
  DrawPipelines depth;
  DrawPipelines shadow;
  std::array<Pipeline, 2> surface;
  std::array<Pipeline, 2> blended;
  /// The same two with rays in mirrors, if anybody ever wanted them.
  std::array<Pipeline, 2> traced_surface;
  std::array<Pipeline, 2> traced_blended;

  std::vector<Pipeline> all() const
  {
    std::vector<Pipeline> out{depth.begin(), depth.end()};
    out.insert(out.end(), {shadow[0], shadow[1], shadow[3]});
    for (auto *pair : {&surface, &blended, &traced_surface, &traced_blended}) {
      if ((*pair)[0]) {
        out.insert(out.end(), pair->begin(), pair->end());
      }
    }
    return out;
  }
};

struct SurfaceObject {
  /// Empty until the first ones are ready.
  SurfacePipelines pipelines;
  f32 reach = 0;
  /// Those that may still be compiling.
  SurfacePipelines next;
  f32 next_reach = 0;
  PipelineStatus status = PipelineStatus::compiling;
  std::string name;
  /// Kept for the day that somebody wants rays.
  SurfaceCode code;
  SurfaceCode next_code;
};

struct SkyObject {
  Pipeline picture;
  Pipeline cube;
  /// Gets blurrier with each level, like that of an environment.
  Texture light;
  /// The light from everywhere on each side of a surface.
  Buffer waves;
};

struct LightProbesObject {
  LightProbesDesc desc;
  GpuProbes gpu;
  /// What probes saw last, what shows of it, and how far away things are.
  Texture wanted;
  Texture light;
  Texture distances;
  /// When each probe last looked, as a number of Impl::probe_looks, or zero.
  std::vector<u64> looked;
  u32 filled = 0;
  /// Seconds that the light still needs to settle.
  f32 settles = 0;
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
  Pipeline find;
  Pipeline arrange;
  Pipeline sort;
  Pipeline pyramid;
  Pipeline clusters;
  Pipeline pick;
  Pipeline occlusion;
  Pipeline smooth;
  Pipeline antialias;
  Pipeline shrink;
  Pipeline grow;
  Pipeline histogram;
  Pipeline exposure;
  Pipeline sky;
  Pipeline tone_map;
  Pipeline particles;
  Pipeline emitters;
  Pipeline probe;
  Pipeline probe_distance;
  Pipeline probe_follow;
  Pipeline fog_light;
  Pipeline fog_sum;
  Pipeline cloud_noise;
  Pipeline clouds;
  Pipeline cloud_shadow;
  Pipeline cloud_volume;
  Pipeline cloud_cover;
  /// Surfaces that also write what the last one needs to let light spread in skin.
  std::array<Pipeline, 2> surface_skin{};
  std::array<Pipeline, 2> traced_skin{};
  Pipeline scatter;
  Pipeline pose;
  Pipeline bounce;
  Pipeline gather;
  Pipeline spread;
  Pipeline unroll;
  Pipeline halve;
  Pipeline blur;
  Pipeline waves;
  /// For materials without a shader of the program.
  SurfacePipelines standard;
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
  u32 past_moves = no_index;
  u32 next_moves = no_index;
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

/// What the entries of fog.hlsl read.
struct FogConstants {
  Vec3 last_camera;
  u32 history = no_index;
  u32 source = no_index;
  u32 target = no_index;
};

/// Cells of haze in front of the camera: across the picture, and into it.
constexpr std::array<u32, 3> fog_grid{160, 90, 64};

/// For one that leaves nothing flat.
Transform inverse(const Transform &m)
{
  Vec3 x{m[0], m[4], m[8]};
  Vec3 y{m[1], m[5], m[9]};
  Vec3 z{m[2], m[6], m[10]};
  Vec3 center{m[3], m[7], m[11]};
  auto volume = dot(x, cross(y, z));
  auto a = cross(y, z) * (1 / volume);
  auto b = cross(z, x) * (1 / volume);
  auto c = cross(x, y) * (1 / volume);
  return {a.x, a.y, a.z, -dot(a, center), b.x, b.y, b.z, -dot(b, center), c.x, c.y, c.z, -dot(c, center)};
}

/// What the entries of probes.hlsl read.
struct ProbeConstants {
  u32 light = no_index;
  u32 depth = no_index;
  u32 views = no_index;
  u32 target = no_index;
  u32 distances = no_index;
  u32 unused = 0;
  std::array<u32, 2> tile{};
  f32 farthest = 0;
  f32 near_distance = 0;
  f32 amount = 0;
  f32 gain = 0;
};

/// Probes that may look around in one picture, those in one box, and the boxes in a scene.
constexpr u32 probe_rate_limit = 16;
constexpr u32 probe_limit = 4096;
constexpr u32 probes_limit = 32;
/// Each probe looks at six sides with so many pixels along each of their edges, as in probes.hlsl.
constexpr u32 probe_sides = 6;
constexpr u32 probe_side = 16;
constexpr f32 probe_near = 0.02f;
/// The lists that a probe draws: one for each side, and the shadows of the sun.
constexpr u32 probe_lists = probe_sides + 1;
constexpr u32 probe_shadow_size = 1024;
/// Texels of a probe along the sides of its tiles, as in lighting.hlsli, and the tiles in a row.
constexpr u32 probe_light_side = 8;
constexpr u32 probe_distance_side = 16;
constexpr u32 probe_columns = 64;
/// Parts of things in instance sets that one side of a probe sees.
constexpr u32 probe_set_limit = 1 << 14;

Vec3 probe_position(const GpuProbes &probes, u32 number)
{
  auto &counts = probes.counts;
  auto along = [&](u32 place, u32 count) {
    return (static_cast<f32>(place) + 0.5f) / static_cast<f32>(count) * 2 - 1;
  };
  return apply(
    probes.transform,
    {
      along(number % counts[0], counts[0]),
      along(number / counts[0] % counts[1], counts[1]),
      along(number / counts[0] / counts[1], counts[2]),
    });
}

/// What ToneMapPS reads.
struct ToneConstants {
  u32 source = no_index;
  u32 bloom = no_index;
  u32 table = no_index;
  u32 next_table = no_index;
  Vec3 tint;
  f32 contrast = 1;
  f32 saturation = 1;
  f32 next = 0;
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

/// Room for the draws of one view. Each surface shader has a bucket in it for each kind of draw.
struct Buckets {
  u32 first = 0;
  /// Where each bucket begins after that, and at last where the next view would.
  std::span<const u32> places;
};

/// The same for instance sets.
struct SetBuckets {
  std::vector<u32> places;
  u32 draw_count = 0;
};

/// An instance to draw after all solid ones.
struct Blended {
  f32 distance = 0;
  GpuInstance gpu;
  const Instance *source = nullptr;
};

/// One draw of instance sets, before they are in order.
struct SetDraw {
  u32 bucket = 0;
  u32 part = 0;
  bool fading = false;
  GpuSetDraw gpu;
};

/// A light probe that may look around in a picture.
struct Look {
  std::size_t box = 0;
  u32 number = 0;
  Vec3 position;
  u64 looked = 0;
};

/// Lists that one draw() fills. They keep their memory for the next.
struct Scratch {
  std::vector<GpuMesh> meshes;
  std::vector<GpuMaterial> materials;
  std::vector<Surface> surfaces;
  std::vector<GpuInstance> instances;
  std::vector<Blended> blended;
  std::vector<Transform> joints;
  std::vector<f32> morph_weights;
  std::vector<RayInstance> rays;
  std::vector<PoseJob> pose_jobs;
  std::vector<GpuSet> sets;
  std::vector<GpuModel> models;
  std::vector<GpuPart> parts;
  std::vector<GpuSetDraw> set_draws;
  std::vector<GpuLight> lights;
  std::vector<CameraView> light_views;
  std::vector<Vec4> light_eyes;
  std::vector<GpuDecal> decals;
  std::vector<f32> distances;
  std::vector<GpuParticle> particles;
  std::vector<GpuEmitter> emitters;
  std::vector<Matrix> light_matrices;
  std::vector<std::byte> material_constants;
  std::vector<SurfacePipelines> shaders;
  std::vector<u32> bucket_instances;
  std::vector<u64> bucket_looks;
  std::vector<std::pair<u32, f32>> shader_places;
  std::vector<SetDraw> all_draws;
  SetBuckets set_buckets;
  std::vector<std::pair<Buffer, InstanceSetObject::Change>> set_changes;
  std::vector<SetInstance> set_changed;
  std::vector<u32> places;
  std::vector<u32> last_places;
  std::vector<u32> probe_places;
  std::vector<GpuProbes> probe_boxes;
  std::vector<LightProbesObject *> probe_objects;
  /// Those whose light still changes.
  std::vector<LightProbesObject *> unsettled;
  std::vector<Look> looks_around;
  std::vector<CameraView> probe_sides;
  std::vector<u64> probe_frames;
  std::vector<Matrix> probe_turns;
  std::vector<CullView> probe_views;
  std::vector<DispatchArguments> dispatches;
  std::vector<CullView> views;
  std::vector<std::byte> bytes;
  std::vector<u32> nothing;

  /// Never written, so it stays zero.
  template <class T>
  std::span<const T> zeros(std::size_t count)
  {
    static_assert(std::is_trivially_copyable_v<T> && alignof(T) == alignof(u32));
    nothing.resize(std::max(nothing.size(), count * sizeof(T) / sizeof(u32)));
    return {reinterpret_cast<const T *>(nothing.data()), count};
  }
};

template <class T>
std::vector<T> &fresh(std::vector<T> &list)
{
  list.clear();
  return list;
}

constexpr u32 set_group = 64;
/// As many groups as one dispatch can have.
constexpr u32 group_limit = 65535;

} // namespace

namespace {

/// What a view remembers of its last picture.
struct ViewState {
  bool transparent = false;
  /// The farthest depth in ever larger blocks of the picture.
  Texture pyramid;
  TextureDesc pyramid_desc;
  CameraView last_camera;
  f32 last_near = 0;

  /// The last picture before tone mapping, and room for the next.
  std::array<Texture, 2> history;
  /// How far each of its pixels had moved.
  std::array<Texture, 2> moves;
  /// What clouds looked like in this picture and the last.
  std::array<Texture, 2> clouds;
  /// Where each look at them ended, and how far away they were.
  std::array<Texture, 2> cloud_guides;
  /// The step that last drew them.
  u32 clouds_step = 0;
  /// The light in each cell of the haze, in this picture and the last, and the step that last found it.
  std::array<Texture, 2> fog;
  u32 fog_step = 0;
  f32 fog_reach = 0;
  Vec3 last_position;
  /// Bounced light with the number of pictures in it, and the normals and distances there. Half the size of the
  /// picture, for the last one and the next.
  std::array<Texture, 2> bounced;
  std::array<Texture, 2> guides;
  /// An average over fewer pictures, which follows changes faster.
  std::array<Texture, 2> recent;
  Buffer exposure;
  u32 width = 0;
  u32 height = 0;
  /// Counts the pictures.
  u32 step = 0;
  Matrix last_view_projection{};
  bool has_history = false;
  /// Scene::constants of the last picture.
  std::vector<std::byte> last_constants;
  RenderStats stats;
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
  Buffer extras;
  /// A Which for each instance, from which each draw reads what it is about.
  Buffer numbers;
  u32 number_limit = 0;
  Buffer arguments;
  u32 argument_limit = 0;
  /// Meshlets to look at, and for each view how often to dispatch.
  Buffer jobs;
  u32 job_limit = 0;
  Buffer dispatches;
  Buffer counts;
  /// How many draws each bucket of each view has.
  Buffer draw_counts;
  u32 draw_count_limit = 0;
  /// What each view found of instance sets, before and after sorting it by draws, and what sorts it.
  Buffer found;
  Buffer sorted;
  u32 found_limit = 0;
  Buffer set_arguments;
  Buffer set_places;
  u32 set_draw_limit = 0;
  Buffer set_counts;
  Buffer set_dispatches;
  /// Two words for each group of things: which of them the first look found hidden.
  Buffer set_hidden;
  u32 set_hidden_limit = 0;
  Buffer clusters;
  Texture shadow_map;
  Buffer histogram;
  /// One number for each material.
  Buffer detail_buffer;
  u32 detail_limit = 0;
  Texture light_shadow_map;
  /// One number for each instance: whether the first look found it hidden.
  Buffer hidden;
  u32 hidden_limit = 0;
  /// Shapes that clouds are made of.
  Texture cloud_noise;
  Texture cloud_shadow;
  Texture cloud_volume;
  /// The sum of the haze up to each place.
  Texture fog_volume;
  /// The sun as the probe that looks around right now sees it.
  Texture probe_shadow;
  /// Counts the pictures in which probes looked around, and the frame of the last one.
  u64 probe_looks = 0;
  u64 probe_frame = 0;
  RayScene ray_scene;
  u32 ray_limit = 0;
  std::vector<PosedMesh> posed;
  /// Meshes that may still shrink.
  std::vector<BuiltMesh> built;
  /// What draw() remembers when it is given no View.
  ViewState main_view;
  Scratch scratch;

  /// Whether new meshes should be ready for rays. draw() takes care of those that were made without.
  std::atomic<bool> wants_rays = false;

  /// Guards everything below.
  std::mutex mutex;
  Ranges vertex_ranges;
  Ranges index_ranges;
  Ranges skin_ranges;
  Ranges morph_ranges;
  Ranges meshlet_ranges;
  Ranges extra_ranges;
  Pool<MeshObject, MeshTag> meshes;
  Pool<MaterialObject, MaterialTag> materials;
  Pool<ModelObject, ModelTag> models;
  Pool<InstanceSetObject, InstanceSetTag> sets;
  Pool<SurfaceObject, SurfaceShaderTag> surface_shaders;
  Pool<EnvironmentObject, EnvironmentTag> environments;
  Pool<ViewState, ViewTag> views;
  Pool<SkyObject, SkyShaderTag> skies;
  Pool<LightProbesObject, LightProbesTag> probes;
  std::vector<OldMesh> old_meshes;
  /// New ones that rays cannot hit yet.
  std::vector<Mesh> unbuilt;
  u64 frame_number = 0;

  struct Counted {
    Readback readback;
    u32 instances = 0;
    u32 last_view = 0;
    View view;
  };

  std::vector<Counted> counted;
  /// What the materials of a frame needed of their textures.
  std::vector<Readback> measured;
  std::vector<f32> detail;

  Impl(Device &device, const RendererOptions &options)
      : device(device), options(options), vertex_ranges(options.vertex_limit), index_ranges(options.index_limit),
        skin_ranges(options.skin_limit), morph_ranges(options.morph_limit),
        meshlet_ranges(detail::meshlet_limit(options.index_limit)), extra_ranges(options.extra_limit / 4)
  {
  }

  ~Impl();
  Result<void> open();
  Result<void> make_pipelines();
  Result<SurfacePipelines> make_surface(const SurfaceCode &code, const std::string &name);
  /// Add what only rays need to the pipelines, if the options ask for rays and the device knows them.
  Result<void> add_rays(SurfacePipelines &surface, const SurfaceCode &code, const std::string &name);
  Result<void> add_rays();
  /// Shadow maps, and buffers with a place for each view, as the options want them.
  Result<void> make_maps();
  Result<void> make_rays(MeshObject &mesh);
  void forget(const SurfacePipelines &old);
  /// Take over functions of the program that are ready by now.
  void settle(SurfaceObject &shader);

  /// With instances that show one side and instances that show both.
  u32 view_limit() const
  {
    return sun_views + options.light_shadows + 1 + probe_rate_limit * probe_lists;
  }

  Result<void> reserve_numbers(u32 instances);
  /// Make room for what instance sets need: things that all views find, draws of all views, and groups.
  Result<void> reserve_sets(u32 things, u32 draws, u32 groups);
  Result<void> reserve_detail(u32 count);
  Result<void> reserve_arguments(u32 instances, u32 draws, u32 looks, u32 bucket_counts);
  void forget(const LightProbesObject &box);
  Result<void> make_probe_shadow();
  /// The state of a view, or that of pictures without one.
  ViewState &state_of(View view);
  void forget(const ViewState &state);
  void build_pyramid(Frame &frame, const ViewState &state, Texture depth);
  Result<void> remember_size(ViewState &state, u32 next_width, u32 next_height);
  void effect(
    Frame &frame,
    std::string_view name,
    Pipeline pipeline,
    Uses uses,
    EffectConstants constants,
    u64 frame_data);
  Result<Texture> bloom(Frame &frame, const ViewState &state, Texture light, u64 frame_data);
  Result<void> prepare(Frame &frame, EnvironmentObject &environment);
  /// Draw the sky of the program into its cube, and find out how much light comes from everywhere.
  Result<void> light_sky(Frame &frame, const SkyObject &sky, u64 frame_data);
  /// Fill all levels of a cube from one with a sharp first level.
  void blur_cube(Frame &frame, Texture sharp, Texture cube);
  /// Get the textures for volumetric fog ready.
  Result<void> prepare_fog(ViewState &state);
  /// Find out how much light is in the haze.
  void light_fog(Frame &frame, ViewState &state, const Scene &scene, bool continues, Uses uses, u64 frame_data);
  /// Get the textures for clouds ready, for pictures of this size.
  Result<void> prepare_clouds(Frame &frame, ViewState &state, u32 picture_width, u32 picture_height);
  /// Returns what lays them over the picture.
  CloudConstants draw_clouds(
    Frame &frame,
    ViewState &state,
    const Scene &scene,
    Texture depth,
    bool continues,
    std::span<const Use> sky,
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
    const ViewState &state,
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
  /// Draw what one list holds of surface shader number shader with its pipelines.
  void draw_instances(
    RenderPass &pass,
    const DrawPipelines &pipelines,
    u32 shader,
    u32 view,
    u32 list,
    const Buckets &buckets,
    u64 frame_data);
  /// The same for what a list shows of instance sets. There is a pipeline for each kind of bucket, or none.
  void draw_sets(
    RenderPass &pass,
    const DrawPipelines &pipelines,
    u32 shader,
    u32 view,
    u32 list,
    const SetBuckets &buckets,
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
      draw_counts,
      found,
      sorted,
      set_arguments,
      set_places,
      set_counts,
      set_dispatches,
      set_hidden,
      extras,
      clusters,
      histogram,
      detail_buffer,
      hidden}) {
    device.destroy(buffer);
  }
  device.destroy(shadow_map);
  device.destroy(light_shadow_map);
  forget(main_view);
  views.each([&](View, const ViewState &state) {
    forget(state);
  });
  for (auto texture : {cloud_noise, cloud_volume, cloud_shadow, fog_volume, probe_shadow}) {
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
  probes.each([&](LightProbes, const LightProbesObject &box) {
    forget(box);
  });
  skies.each([&](SkyShader, const SkyObject &sky) {
    device.destroy(sky.picture);
    device.destroy(sky.cube);
    device.destroy(sky.light);
    device.destroy(sky.waves);
  });
  auto &p = pipelines;
  for (auto pipeline :
    {p.cull,
      p.meshlets,
      p.find,
      p.arrange,
      p.sort,
      p.pyramid,
      p.pick,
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
      p.particles,
      p.emitters,
      p.probe,
      p.probe_distance,
      p.probe_follow,
      p.fog_light,
      p.fog_sum,
      p.cloud_noise,
      p.clouds,
      p.cloud_shadow,
      p.cloud_volume,
      p.cloud_cover,
      p.surface_skin[0],
      p.surface_skin[1],
      p.traced_skin[0],
      p.traced_skin[1],
      p.scatter,
      p.pose,
      p.bounce,
      p.gather,
      p.spread,
      p.unroll,
      p.halve,
      p.blur,
      p.waves}) {
    device.destroy(pipeline);
  }
  sets.each([&](InstanceSet, const InstanceSetObject &set) {
    if (set.own) {
      device.destroy(set.buffer);
    }
  });
  forget(p.standard);
  surface_shaders.each([&](SurfaceShader, const SurfaceObject &shader) {
    forget(shader.pipelines);
    forget(shader.next);
  });
}

ViewState &Renderer::Impl::state_of(View view)
{
  if (!view) {
    return main_view;
  }
  auto *state = views.find(view);
  require(state, "This view was destroyed or never existed");
  return *state;
}

void Renderer::Impl::forget(const ViewState &state)
{
  for (auto *pair :
    {&state.history,
      &state.moves,
      &state.clouds,
      &state.cloud_guides,
      &state.bounced,
      &state.guides,
      &state.recent,
      &state.fog}) {
    device.destroy((*pair)[0]);
    device.destroy((*pair)[1]);
  }
  device.destroy(state.pyramid);
  device.destroy(state.exposure);
}

void Renderer::Impl::forget(const LightProbesObject &box)
{
  device.destroy(box.wanted);
  device.destroy(box.light);
  device.destroy(box.distances);
}

Result<void> Renderer::Impl::make_probe_shadow()
{
  if (probe_shadow) {
    return {};
  }
  auto made = device.create_texture({
    .format = depth_format,
    .width = probe_shadow_size,
    .height = probe_shadow_size,
    // Shaders expect several, as the sun has for the camera.
    .layers = 2,
    .name = "Sun shadows for probes",
  });
  if (!made) {
    return fail(made.error());
  }
  probe_shadow = *made;
  return {};
}

void Renderer::Impl::forget(const SurfacePipelines &old)
{
  for (auto pipeline : old.all()) {
    device.destroy(pipeline);
  }
}

Result<SurfacePipelines> Renderer::Impl::make_surface(const SurfaceCode &code, const std::string &name)
{
  SurfacePipelines out;
  Result<void> result;
  auto keep = [&](const Result<Pipeline> &made) {
    if (!made) {
      result = fail(made.error());
    }
    return made.value_or(Pipeline{});
  };
  for (u32 both : {0u, 1u}) {
    GraphicsPipelineDesc depth{
      .vertex = code.vertex,
      .inputs = {{.semantic = "INSTANCE", .format = Format::rgba32_uint, .per_instance = true}},
      .depth = depth_format,
      .cull = both ? Cull::none : Cull::back,
    };
    auto surface = depth;
    auto holes = depth;
    holes.pixel = code.cutout;
    depth.name = name + ": depth";
    holes.name = depth.name + ", holes";
    out.depth[both ? 3 : 0] = keep(device.create_pipeline(depth));
    out.depth[both ? 1 : 2] = keep(device.create_pipeline(holes));
    depth.depth_clip = false;
    depth.name = name + ": shadow";
    out.shadow[both ? 3 : 0] = keep(device.create_pipeline(depth));
    if (both) {
      // Shadows have none that fade.
      holes.depth_clip = false;
      holes.name = depth.name + ", holes";
      out.shadow[1] = keep(device.create_pipeline(holes));
    }
    surface.pixel = code.pixel;
    surface.colors = {{light_format}, {motion_format}};
    surface.depth_write = false;
    // Whatever shows was already found, including the holes of cutouts.
    surface.depth_compare = Compare::equal;
    surface.name = name;
    out.surface[both] = keep(device.create_pipeline(surface));
    surface.colors = {{light_format, Blend::alpha}, {.format = motion_format, .write_mask = 0}};
    surface.depth_compare = Compare::greater_equal;
    surface.name = name + ": blended";
    out.blended[both] = keep(device.create_pipeline(surface));
  }
  if (result) {
    result = add_rays(out, code, name);
  }
  if (!result) {
    forget(out);
    return fail(result.error());
  }
  return out;
}

Result<void> Renderer::Impl::add_rays(SurfacePipelines &surface, const SurfaceCode &code, const std::string &name)
{
  bool wanted = options.ray_traced_reflections && uses_rays() && code.traced;
  if (!wanted || surface.traced_surface[0]) {
    return {};
  }
  Result<void> result;
  auto keep = [&](const Result<Pipeline> &made) {
    if (!made) {
      result = fail(made.error());
    }
    return made.value_or(Pipeline{});
  };
  std::array<Pipeline, 2> solid;
  std::array<Pipeline, 2> blended;
  for (u32 both : {0u, 1u}) {
    GraphicsPipelineDesc desc{
      .vertex = code.vertex,
      .pixel = code.traced,
      .inputs = {{.semantic = "INSTANCE", .format = Format::rgba32_uint, .per_instance = true}},
      .colors = {{light_format}, {motion_format}},
      .depth = depth_format,
      .depth_compare = Compare::equal,
      .depth_write = false,
      .cull = both ? Cull::none : Cull::back,
      .name = name + ": rays",
    };
    solid[both] = keep(device.create_pipeline(desc));
    desc.colors = {{light_format, Blend::alpha}, {.format = motion_format, .write_mask = 0}};
    desc.depth_compare = Compare::greater_equal;
    desc.name = name + ": blended, rays";
    blended[both] = keep(device.create_pipeline(desc));
  }
  if (!result) {
    for (auto pipeline : {solid[0], solid[1], blended[0], blended[1]}) {
      device.destroy(pipeline);
    }
    return result;
  }
  surface.traced_surface = solid;
  surface.traced_blended = blended;
  return result;
}

Result<void> Renderer::Impl::add_rays()
{
  Result<void> result;
  auto make = [&](Pipeline &pipeline, auto &&desc) {
    if (!pipeline && result) {
      auto made = device.create_pipeline(desc);
      pipeline = made.value_or(Pipeline{});
      if (!made) {
        result = fail(made.error());
      }
    }
  };
  if (traces()) {
    make(pipelines.bounce, ComputePipelineDesc{embedded(BounceCS), "Bounce"});
    make(pipelines.gather, ComputePipelineDesc{embedded(GatherCS), "Gather"});
    make(pipelines.spread, ComputePipelineDesc{embedded(SpreadCS), "Spread"});
  }
  if (uses_rays()) {
    make(pipelines.pose, ComputePipelineDesc{embedded(PoseCS), "Pose"});
  }
  for (u32 both : {0u, 1u}) {
    GraphicsPipelineDesc skin{
      .vertex = embedded(SurfaceVS),
      .pixel = embedded(SurfacePSSkin),
      .inputs = {{.semantic = "INSTANCE", .format = Format::rgba32_uint, .per_instance = true}},
      .colors = {{light_format}, {motion_format}, {light_format}, {skin_format}},
      .depth = depth_format,
      .depth_compare = Compare::equal,
      .depth_write = false,
      .cull = both ? Cull::none : Cull::back,
      .name = "Surface with skin",
    };
    make(pipelines.surface_skin[both], skin);
    if (options.ray_traced_reflections && uses_rays()) {
      skin.pixel = embedded(SurfacePSTracedSkin);
      make(pipelines.traced_skin[both], skin);
    }
  }
  if (!result) {
    return result;
  }
  result = add_rays(
    pipelines.standard,
    {.vertex = embedded(SurfaceVS), .traced = embedded(SurfacePSTraced)},
    "Surface");
  std::scoped_lock lock(mutex);
  surface_shaders.each([&](SurfaceShader, SurfaceObject &shader) {
    if (result && shader.pipelines.depth[0]) {
      result = add_rays(shader.pipelines, shader.code, shader.name);
    }
    if (result && shader.next.depth[0]) {
      result = add_rays(shader.next, shader.next_code, shader.name);
    }
  });
  return result;
}

void Renderer::Impl::settle(SurfaceObject &shader)
{
  if (shader.status != PipelineStatus::compiling) {
    return;
  }
  auto worst = PipelineStatus::ready;
  for (auto pipeline : shader.next.all()) {
    auto status = device.status(pipeline);
    if (status == PipelineStatus::compiling) {
      return;
    }
    worst = status == PipelineStatus::failed ? status : worst;
  }
  shader.status = worst;
  if (worst == PipelineStatus::failed) {
    log(LogLevel::error, std::format("{} failed to compile for this card. What was there before stays", shader.name));
    forget(shader.next);
  } else {
    forget(shader.pipelines);
    shader.pipelines = shader.next;
    shader.reach = shader.next_reach;
    shader.code = shader.next_code;
  }
  shader.next = {};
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
  pipelines.find = keep(device.create_pipeline(ComputePipelineDesc{embedded(FindCS), "Find in sets"}));
  pipelines.arrange = keep(device.create_pipeline(ComputePipelineDesc{embedded(ArrangeCS), "Arrange sets"}));
  pipelines.sort = keep(device.create_pipeline(ComputePipelineDesc{embedded(SortCS), "Sort sets"}));
  pipelines.pyramid = keep(device.create_pipeline(ComputePipelineDesc{embedded(PyramidCS), "Depth pyramid"}));
  pipelines.clusters = keep(device.create_pipeline(ComputePipelineDesc{embedded(ClustersCS), "Light clusters"}));
  pipelines.unroll = keep(device.create_pipeline(ComputePipelineDesc{embedded(UnrollCS), "Unroll environment"}));
  pipelines.halve = keep(device.create_pipeline(ComputePipelineDesc{embedded(HalveCS), "Halve environment"}));
  pipelines.blur = keep(device.create_pipeline(ComputePipelineDesc{embedded(BlurCS), "Blur environment"}));
  pipelines.waves = keep(device.create_pipeline(ComputePipelineDesc{embedded(WavesCS), "Light of the sky"}));
  pipelines.pick = keep(device.create_pipeline(ComputePipelineDesc{embedded(PickCS), "Pick"}));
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
  pipelines.probe = keep(device.create_pipeline(ComputePipelineDesc{embedded(ProbeCS), "Light of probes"}));
  pipelines.probe_distance = keep(
    device.create_pipeline(ComputePipelineDesc{embedded(ProbeDistanceCS), "Distances of probes"}));
  pipelines.probe_follow = keep(
    device.create_pipeline(ComputePipelineDesc{embedded(ProbeFollowCS), "Change of probes"}));
  pipelines.fog_light = keep(device.create_pipeline(ComputePipelineDesc{embedded(FogLightCS), "Light in fog"}));
  pipelines.fog_sum = keep(device.create_pipeline(ComputePipelineDesc{embedded(FogSumCS), "Sum of fog"}));
  pipelines.cloud_noise = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudNoiseCS), "Cloud noise"}));
  pipelines.clouds = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudsCS), "Clouds"}));
  pipelines.cloud_shadow = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudShadowCS), "Cloud shadows"}));
  pipelines.cloud_volume = keep(device.create_pipeline(ComputePipelineDesc{embedded(CloudVolumeCS), "Cloud volume"}));
  auto standard = make_surface(
    {
      .vertex = embedded(SurfaceVS),
      .cutout = embedded(CutoutPS),
      .pixel = embedded(SurfacePS),
      .traced = embedded(SurfacePSTraced),
    },
    "Surface");
  if (!standard) {
    return fail(standard.error());
  }
  pipelines.standard = *standard;
  if (result) {
    result = add_rays();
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
  constexpr u32 cluster_count = cluster_grid[0] * cluster_grid[1] * cluster_grid[2];
  extras = keep(device.create_buffer({.size = std::max(options.extra_limit / 4, 1u) * 4, .name = "Extra vertex data"}));
  clusters = keep(device.create_buffer(
    {.size = cluster_count * cluster_words * 4, .stride = 4, .storage = true, .name = "Light clusters"}));
  std::vector<u32> zero(128);
  histogram = keep(device.create_buffer({.size = 512, .stride = 4, .storage = true, .name = "Histogram"}));
  if (histogram) {
    if (auto cleared = device.upload(histogram, std::as_bytes(std::span(zero))); !cleared) {
      return cleared;
    }
  }
  if (result) {
    result = make_maps();
  }
  return result;
}

Result<void> Renderer::Impl::make_maps()
{
  Result<void> result;
  auto keep = [&]<class T>(const Result<T> &made) {
    if (!made) {
      result = fail(made.error());
    }
    return made.value_or(T{});
  };
  auto buffer = [&](u32 stride, const char *name) {
    return keep(
      device.create_buffer({.size = u64{view_limit()} * stride, .stride = stride, .storage = true, .name = name}));
  };
  std::array<Buffer *, 4> old_buffers{&dispatches, &set_dispatches, &set_counts, &counts};
  std::array<Buffer, 4> buffers{
    buffer(sizeof(DispatchArguments), "Meshlet dispatches"),
    buffer(sizeof(DispatchArguments), "Dispatches of sets"),
    buffer(sizeof(u32), "Counts of sets"),
    buffer(sizeof(DrawCounts), "Draw counts"),
  };
  std::array<Texture *, 2> old_maps{&shadow_map, &light_shadow_map};
  std::array<Texture, 2> maps;
  maps[0] = keep(device.create_texture({
    .format = depth_format,
    .width = options.shadow_size,
    .height = options.shadow_size,
    .layers = cascade_count,
    .name = "Sun shadows",
  }));
  if (options.light_shadows) {
    maps[1] = keep(device.create_texture({
      .format = depth_format,
      .width = options.light_shadow_size,
      .height = options.light_shadow_size,
      .layers = options.light_shadows,
      .name = "Light shadows",
    }));
  }
  // Either all of them change or none.
  for (std::size_t i = 0; i < buffers.size(); ++i) {
    device.destroy(result ? *old_buffers[i] : buffers[i]);
    if (result) {
      *old_buffers[i] = buffers[i];
    }
  }
  for (std::size_t i = 0; i < maps.size(); ++i) {
    device.destroy(result ? *old_maps[i] : maps[i]);
    if (result) {
      *old_maps[i] = maps[i];
    }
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
  std::vector<Which> all_numbers(std::max({instances, number_limit * 2, 1024u}));
  for (u32 i = 0; i < all_numbers.size(); ++i) {
    all_numbers[i].instance = i;
  }
  auto made = device.create_buffer(std::span<const Which>(all_numbers), "Instance numbers");
  if (!made) {
    return fail(made.error());
  }
  device.destroy(numbers);
  numbers = *made;
  number_limit = static_cast<u32>(all_numbers.size());
  return {};
}

Result<void> Renderer::Impl::reserve_sets(u32 things, u32 draws, u32 groups)
{
  Result<void> result;
  auto grow = [&](std::initializer_list<Buffer *> buffers, u32 &limit, u32 wanted, u32 stride, const char *name) {
    if (wanted <= limit) {
      return;
    }
    auto next = std::max({wanted, limit + limit / 2, 1024u});
    for (auto *buffer : buffers) {
      auto made = device.create_buffer({.size = u64{next} * stride, .stride = stride, .storage = true, .name = name});
      if (!made) {
        result = fail(made.error());
        return;
      }
      device.destroy(*buffer);
      *buffer = *made;
    }
    limit = next;
  };
  grow({&found, &sorted}, found_limit, things, sizeof(Which), "Found in sets");
  auto last_draws = set_draw_limit;
  grow({&set_arguments}, set_draw_limit, draws, sizeof(BatchedArguments), "Draws of sets");
  set_draw_limit = last_draws;
  grow({&set_places}, set_draw_limit, draws, sizeof(u32), "Places of sets");
  grow({&set_hidden}, set_hidden_limit, groups, sizeof(u32) * 2, "Hidden in sets");
  return result;
}

Result<void> Renderer::Impl::reserve_arguments(u32 instances, u32 draws, u32 looks, u32 bucket_counts)
{
  if (bucket_counts > draw_count_limit) {
    auto limit = std::max(bucket_counts, draw_count_limit * 2);
    auto made = device.create_buffer({.size = u64{limit} * 4, .stride = 4, .storage = true, .name = "Bucket counts"});
    if (!made) {
      return fail(made.error());
    }
    device.destroy(draw_counts);
    draw_counts = *made;
    draw_count_limit = limit;
  }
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

Result<void> Renderer::Impl::remember_size(ViewState &state, u32 next_width, u32 next_height)
{
  bool complete = !traces() || state.bounced[0];
  if (next_width == state.width && next_height == state.height && complete) {
    return {};
  }
  state.width = 0;
  state.height = 0;
  state.has_history = false;
  if (!state.exposure) {
    auto made = device.create_buffer({.size = 4, .stride = 4, .storage = true, .name = "Exposure"});
    if (!made) {
      return fail(made.error());
    }
    state.exposure = *made;
  }
  auto half = [](u32 size) {
    return std::bit_floor(std::max(size, 2u) - 1);
  };
  state.pyramid_desc = {
    .format = Format::r32_float,
    .width = half(next_width),
    .height = half(next_height),
    .mips = 0,
    .storage = true,
    .name = "Depth pyramid",
  };
  device.destroy(state.pyramid);
  state.pyramid = {};
  auto blocks = device.create_texture(state.pyramid_desc);
  if (!blocks) {
    return fail(blocks.error());
  }
  state.pyramid = *blocks;
  state.pyramid_desc = device.description(state.pyramid);
  for (auto &texture : state.history) {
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
  for (auto &texture : state.moves) {
    device.destroy(texture);
    texture = {};
    auto made = device.create_texture({
      .format = motion_format,
      .width = next_width,
      .height = next_height,
      .storage = true,
      .name = "Past motion",
    });
    if (!made) {
      return fail(made.error());
    }
    texture = *made;
  }
  for (auto *pair : {&state.bounced, &state.guides, &state.recent}) {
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
  state.width = next_width;
  state.height = next_height;
  return {};
}

void Renderer::Impl::build_pyramid(Frame &frame, const ViewState &state, Texture depth)
{
  struct {
    u32 source;
    u32 target;
    std::array<u32, 2> source_size;
    std::array<u32, 2> size;
  } constants{};

  auto &drawn = device.description(depth);
  constants.size = {drawn.width, drawn.height};
  for (u32 i = 0; i < state.pyramid_desc.mips; ++i) {
    TextureRange from{.mip = i ? i - 1 : 0, .mips = 1};
    auto source = i ? state.pyramid : depth;
    auto pass = frame.compute({
      .name = "Depth pyramid",
      .uses = {{source, Access::sampled, from}, {state.pyramid, Access::storage, {.mip = i, .mips = 1}}},
    });
    constants.source = device.sampled(source, from);
    constants.target = device.storage(state.pyramid, i);
    constants.source_size = constants.size;
    constants.size = {std::max(1u, state.pyramid_desc.width >> i), std::max(1u, state.pyramid_desc.height >> i)};
    pass.bind(pipelines.pyramid);
    pass.constants(constants);
    pass.dispatch((constants.size[0] + 7) / 8, (constants.size[1] + 7) / 8);
  }
}

void Renderer::Impl::effect(
  Frame &frame,
  std::string_view name,
  Pipeline pipeline,
  Uses uses,
  EffectConstants constants,
  u64 frame_data)
{
  auto pass = frame.compute({.name = name, .uses = std::move(uses)});
  pass.bind(pipeline);
  pass.uniforms(1, frame_data);
  pass.constants(constants);
  auto groups = [](f32 size) {
    return (static_cast<u32>(size) + 7) / 8;
  };
  pass.dispatch(groups(constants.size.x), groups(constants.size.y));
}

Result<void> Renderer::Impl::prepare_fog(ViewState &state)
{
  for (auto *texture : {&state.fog[0], &state.fog[1], &fog_volume}) {
    if (*texture) {
      continue;
    }
    auto made = device.create_texture({
      .kind = TextureKind::volume,
      .format = light_format,
      .width = fog_grid[0],
      .height = fog_grid[1],
      .depth = fog_grid[2],
      .storage = true,
      .name = "Fog",
    });
    if (!made) {
      return fail(made.error());
    }
    *texture = *made;
    state.fog_step = 0;
  }
  return {};
}

void Renderer::Impl::light_fog(
  Frame &frame,
  ViewState &state,
  const Scene &scene,
  bool continues,
  Uses uses,
  u64 frame_data)
{
  auto next = state.step % 2;
  FogConstants constants{.last_camera = state.last_position, .target = device.storage(state.fog[next])};
  uses.emplace_back(state.fog[next], Access::storage);
  if (continues && state.fog_step + 1 == state.step && state.fog_reach == scene.fog.reach) {
    constants.history = device.sampled(state.fog[1 - next]);
    uses.emplace_back(state.fog[1 - next], Access::sampled);
  }
  state.fog_step = state.step;
  state.fog_reach = scene.fog.reach;
  {
    auto pass = frame.compute({.name = "Light in fog", .uses = std::move(uses)});
    pass.bind(pipelines.fog_light);
    pass.uniforms(1, frame_data);
    pass.constants(constants);
    pass.dispatch(fog_grid[0] / 4, (fog_grid[1] + 3) / 4, fog_grid[2] / 4);
  }
  auto pass = frame.compute({
    .name = "Sum of fog",
    .uses = {{state.fog[next], Access::sampled}, {fog_volume, Access::storage}},
  });
  pass.bind(pipelines.fog_sum);
  pass.uniforms(1, frame_data);
  pass.constants(FogConstants{.source = device.sampled(state.fog[next]), .target = device.storage(fog_volume)});
  pass.dispatch(fog_grid[0] / 8, (fog_grid[1] + 7) / 8);
}

Result<void> Renderer::Impl::prepare_clouds(Frame &frame, ViewState &state, u32 picture_width, u32 picture_height)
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
  Texture *kept[] = {&state.clouds[0], &state.clouds[1], &state.cloud_guides[0], &state.cloud_guides[1]};
  for (auto *texture : kept) {
    bool fits = *texture && device.description(*texture).width == half_width &&
      device.description(*texture).height == half_height;
    if (fits) {
      continue;
    }
    device.destroy(*texture);
    *texture = {};
    state.clouds_step = 0;
    bool guide = texture == &state.cloud_guides[0] || texture == &state.cloud_guides[1];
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
  ViewState &state,
  const Scene &scene,
  Texture depth,
  bool continues,
  std::span<const Use> sky,
  std::optional<Vec2> shadow_center,
  bool volume,
  u64 frame_data)
{
  auto &desc = scene.clouds;
  auto next = state.step % 2;
  auto &size = device.description(state.clouds[next]);
  auto top = cloud_top(desc);
  auto altitude = scene.camera.position.y;
  // Around the camera they need a closer look.
  bool among = altitude > desc.bottom && altitude < top;
  CloudConstants constants{
    .target = device.storage(state.clouds[next]),
    .noise = device.sampled(cloud_noise),
    .steps = among ? 96u : 64u,
    .size = {static_cast<f32>(size.width), static_cast<f32>(size.height)},
    .bottom = desc.bottom,
    .top = top,
    .offset = desc.offset,
    .cover = std::clamp(desc.cover, 0.0f, 1.0f),
    .density = desc.density,
    .scale = std::max(desc.size, 1.0f),
    .guide = device.storage(state.cloud_guides[next]),
  };
  Uses uses{
    {state.clouds[next], Access::storage},
    {state.cloud_guides[next], Access::storage},
    {cloud_noise, Access::sampled},
    {depth, Access::sampled},
  };
  uses.insert(uses.end(), sky.begin(), sky.end());
  if (continues && state.clouds_step + 1 == state.step) {
    constants.history = device.sampled(state.clouds[1 - next]);
    constants.last_guide = device.sampled(state.cloud_guides[1 - next]);
    uses.emplace_back(state.clouds[1 - next], Access::sampled);
    uses.emplace_back(state.cloud_guides[1 - next], Access::sampled);
  }
  state.clouds_step = state.step;
  auto run = [&](const char *name, Pipeline pipeline, Uses used, const CloudConstants &values) {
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
    Uses used{{cloud_volume, Access::storage}, {cloud_noise, Access::sampled}};
    used.insert(used.end(), sky.begin(), sky.end());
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
  constants.target = device.sampled(state.clouds[next]);
  constants.guide = device.sampled(state.cloud_guides[next]);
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
    Uses uses;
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
  const ViewState &state,
  Texture depth,
  const std::array<Texture, 2> &rooms,
  Texture past,
  bool continues,
  std::span<const Use> more,
  u64 frame_data)
{
  auto next = state.step % 2;
  auto last = 1 - next;
  auto &desc = device.description(state.bounced[0]);
  BounceConstants constants{
    .target = device.storage(rooms[0]),
    .guide = device.storage(state.guides[next]),
    .last_guide = device.sampled(state.guides[last]),
    .size = {static_cast<f32>(desc.width), static_cast<f32>(desc.height)},
  };
  auto run = [&](std::string_view name, Pipeline pipeline, Uses uses) {
    auto pass = frame.compute({.name = name, .uses = std::move(uses)});
    pass.bind(pipeline);
    pass.uniforms(1, frame_data);
    pass.constants(constants);
    pass.dispatch((desc.width + 7) / 8, (desc.height + 7) / 8);
  };
  Uses uses{
    {device.buffer(ray_scene), Access::rays},
    {depth, Access::sampled},
    {rooms[0], Access::storage},
    {state.guides[next], Access::storage},
  };
  uses.insert(uses.end(), more.begin(), more.end());
  if (past) {
    uses.emplace_back(past, Access::sampled);
  }
  if (continues) {
    uses.emplace_back(state.guides[last], Access::sampled);
  }
  run("Bounce light", pipelines.bounce, uses);

  constants.source = device.sampled(rooms[0]);
  constants.target = device.storage(state.bounced[next]);
  constants.guide = device.sampled(state.guides[next]);
  constants.recent = device.storage(state.recent[next]);
  uses = {
    {rooms[0], Access::sampled},
    {state.guides[next], Access::sampled},
    {state.bounced[next], Access::storage},
    {state.recent[next], Access::storage},
  };
  if (continues) {
    constants.history = device.sampled(state.bounced[last]);
    constants.last_recent = device.sampled(state.recent[last]);
    uses.emplace_back(state.recent[last], Access::sampled);
    uses.emplace_back(state.bounced[last], Access::sampled);
    uses.emplace_back(state.guides[last], Access::sampled);
  }
  run("Gather light", pipelines.gather, uses);

  // The first round reads what was gathered, and the last one ends in the second room.
  auto from = state.bounced[next];
  for (u32 i = 0; i < 4; ++i) {
    auto to = rooms[i % 2];
    constants.source = device.sampled(from);
    constants.target = device.storage(to);
    constants.step = 1u << i;
    run(
      "Spread light",
      pipelines.spread,
      {{from, Access::sampled}, {state.guides[next], Access::sampled}, {to, Access::storage}});
    from = to;
  }
}

namespace {

/// What the entries of environment.hlsl read.
struct CubeConstants {
  u32 source = no_index;
  u32 target = no_index;
  u32 size = 0;
  f32 source_size = 0;
  f32 roughness = 0;
};

} // namespace

void Renderer::Impl::blur_cube(Frame &frame, Texture sharp, Texture cube)
{
  auto &desc = device.description(sharp);
  auto levels = device.description(cube).mips;
  CubeConstants constants{.source_size = static_cast<f32>(desc.width)};
  auto run = [&](std::string_view name, Pipeline pipeline, Use source, Texture target, u32 level) {
    Use written{target, Access::storage, {.mip = level, .mips = 1}};
    auto pass = frame.compute({.name = name, .uses = {source, written}});
    constants.target = device.storage(target, level);
    constants.size = desc.width >> level;
    pass.bind(pipeline);
    pass.constants(constants);
    pass.dispatch((constants.size + 7) / 8, (constants.size + 7) / 8, 6);
  };
  for (u32 i = 1; i < desc.mips; ++i) {
    TextureRange above{.mip = i - 1, .mips = 1};
    constants.source = device.sampled(sharp, above);
    run("Halve environment", pipelines.halve, {sharp, Access::sampled, above}, sharp, i);
  }
  constants.source = device.sampled(sharp);
  for (u32 i = 0; i < levels; ++i) {
    constants.roughness = static_cast<f32>(i) / static_cast<f32>(levels - 1);
    // Level 0 stays sharp.
    run("Blur environment", i ? pipelines.blur : pipelines.halve, {sharp, Access::sampled}, cube, i);
  }
}

Result<void> Renderer::Impl::prepare(Frame &frame, EnvironmentObject &environment)
{
  if (environment.ready) {
    return {};
  }
  auto desc = device.description(environment.cube);
  desc.mips = 0;
  desc.name = "Sharp environment";
  auto sharp = frame.temporary(desc);
  if (!sharp) {
    return fail(sharp.error());
  }
  {
    auto pass = frame.compute({
      .name = "Unroll environment",
      .uses = {{environment.picture, Access::sampled}, {*sharp, Access::storage, {.mip = 0, .mips = 1}}},
    });
    pass.bind(pipelines.unroll);
    pass.constants(
      CubeConstants{
        .source = device.sampled(environment.picture),
        .target = device.storage(*sharp, 0),
        .size = desc.width,
      });
    pass.dispatch((desc.width + 7) / 8, (desc.width + 7) / 8, 6);
  }
  blur_cube(frame, *sharp, environment.cube);
  frame.release(*sharp);
  device.destroy(environment.picture);
  environment.picture = {};
  environment.ready = true;
  return {};
}

Result<void> Renderer::Impl::light_sky(Frame &frame, const SkyObject &sky, u64 frame_data)
{
  auto desc = device.description(sky.light);
  desc.mips = 0;
  desc.name = "Sharp sky";
  auto sharp = frame.temporary(desc);
  if (!sharp) {
    return fail(sharp.error());
  }
  {
    auto pass = frame.compute({.name = "Sky", .uses = {{*sharp, Access::storage, {.mip = 0, .mips = 1}}}});
    pass.bind(sky.cube);
    pass.uniforms(1, frame_data);
    pass.constants(std::array<u32, 2>{device.storage(*sharp, 0), desc.width});
    pass.dispatch((desc.width + 7) / 8, (desc.width + 7) / 8, 6);
  }
  blur_cube(frame, *sharp, sky.light);
  {
    // The level with 8 texels along each side is enough for light that changes this slowly.
    TextureRange level{.mip = static_cast<u32>(std::bit_width(desc.width)) - 4, .mips = 1};
    auto pass = frame.compute({
      .name = "Light of the sky",
      .uses = {{*sharp, Access::sampled, level}, {sky.waves, Access::storage}},
    });
    pass.bind(pipelines.waves);
    pass.constants(
      CubeConstants{
        .source = device.sampled(*sharp, level),
        .target = device.storage(sky.waves),
        .size = 8,
      });
    pass.dispatch(1);
  }
  frame.release(*sharp);
  return {};
}

Result<Texture> Renderer::Impl::bloom(Frame &frame, const ViewState &state, Texture light, u64 frame_data)
{
  auto level_size = [&](u32 level) {
    return Vec2{
      static_cast<f32>(std::max(1u, state.width >> (level + 1))),
      static_cast<f32>(std::max(1u, state.height >> (level + 1)))};
  };
  List<Texture, bloom_levels> levels;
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
  MeshObject room;
  auto take = [](Ranges &ranges, u32 size, u32 &first, u32 &taken) {
    if (!size) {
      return true;
    }
    auto place = ranges.take(size);
    first = place.value_or(0);
    taken = place ? size : 0;
    return place.has_value();
  };
  bool complete = take(vertex_ranges, mesh.vertices, room.gpu.first_vertex, room.vertices) &&
    take(index_ranges, mesh.indices, room.first_index, room.indices) &&
    take(skin_ranges, mesh.skins, room.gpu.first_skin, room.skins) &&
    take(morph_ranges, mesh.morph_vertices, room.gpu.first_morph, room.morph_vertices) &&
    take(meshlet_ranges, mesh.meshlets, room.first_meshlet, room.meshlets) &&
    take(extra_ranges, mesh.extras, room.first_extra, room.extras);
  if (!complete) {
    give_back(room);
    return false;
  }
  mesh.gpu.first_vertex = room.gpu.first_vertex;
  mesh.first_index = room.first_index;
  mesh.gpu.first_skin = room.gpu.first_skin;
  mesh.gpu.first_morph = room.gpu.first_morph;
  mesh.first_meshlet = room.first_meshlet;
  mesh.first_extra = room.first_extra;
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
  give(extra_ranges, mesh.first_extra, mesh.extras);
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
    if (!device.read(readback, scratch.bytes)) {
      return false;
    }
    std::span values(reinterpret_cast<const u32 *>(scratch.bytes.data()), scratch.bytes.size() / sizeof(u32));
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
    if (!device.read(entry.readback, scratch.bytes)) {
      return false;
    }
    std::span views(
      reinterpret_cast<const DrawCounts *>(scratch.bytes.data()),
      scratch.bytes.size() / sizeof(DrawCounts));
    auto *state = entry.view ? this->views.find(entry.view) : &main_view;
    if (!state) {
      return true;
    }
    auto &stats = state->stats;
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
    for (auto &view : views.first(entry.last_view + 1)) {
      stats.lost += view.lost;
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
    .translucency = desc.translucency,
  };
  if (desc.surface == Surface::blended) {
    gpu.flags |= blended_flag;
  } else {
    // 71 percent of the light comes out within three times this.
    gpu.scatter = desc.scatter_color * (std::max(desc.scatter_distance, 0.0f) / 3);
  }
  if (desc.surface == Surface::cutout || desc.surface == Surface::soft) {
    gpu.flags |= cutout_flag;
  }
  if (desc.surface == Surface::soft) {
    gpu.flags |= soft_flag;
  }
  if (desc.hair) {
    gpu.flags |= hair_flag;
  }
  if (desc.two_sided) {
    gpu.flags |= two_sided_flag;
  }
  if (!desc.decals) {
    gpu.flags |= unpainted_flag;
  }
  MaterialObject out{
    .gpu = gpu,
    .surface = desc.surface,
    .shader = desc.shader,
    .constants = {desc.constants.begin(), desc.constants.end()},
  };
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
  const DrawPipelines &kinds,
  u32 shader,
  u32 view,
  u32 list,
  const Buckets &buckets,
  u64 frame_data)
{
  pass.uniforms(1, frame_data);
  pass.constants(view);
  pass.indices(indices);
  pass.vertices(0, numbers, sizeof(Which));
  auto bucket_count = buckets.places.size() - 1;
  for (u32 kind = 0; kind < draw_kinds; ++kind) {
    auto bucket = shader * draw_kinds + kind;
    auto room = buckets.places[bucket + 1] - buckets.places[bucket];
    if (room && pass.bind(kinds[kind])) {
      pass.draw_indexed_batched(
        arguments,
        u64{buckets.first + buckets.places[bucket]} * sizeof(BatchedArguments),
        room,
        draw_counts,
        (u64{list} * bucket_count + bucket) * sizeof(u32));
    }
  }
}

void Renderer::Impl::draw_sets(
  RenderPass &pass,
  const DrawPipelines &kinds,
  u32 shader,
  u32 view,
  u32 list,
  const SetBuckets &buckets,
  u64 frame_data)
{
  pass.uniforms(1, frame_data);
  pass.constants(view);
  pass.indices(indices);
  pass.vertices(0, sorted, sizeof(Which));
  for (u32 kind = 0; kind < draw_kinds; ++kind) {
    auto first = buckets.places[shader * draw_kinds + kind];
    auto count = buckets.places[shader * draw_kinds + kind + 1] - first;
    if (count && kinds[kind] && pass.bind(kinds[kind])) {
      auto place = u64{list} * buckets.draw_count + first;
      pass.draw_indexed_batched(set_arguments, place * sizeof(BatchedArguments), count);
    }
  }
}

Result<Renderer> Renderer::create(Device &device, const RendererOptions &options)
{
  if (!options.vertex_limit || !options.index_limit || !options.shadow_size || options.level_error <= 0) {
    return fail(Errc::invalid_argument);
  }
  auto impl = std::make_unique<Impl>(device, options);
  impl->wants_rays = impl->uses_rays();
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

Result<void> Renderer::Impl::make_rays(MeshObject &mesh)
{
  if (mesh.rays || mesh.gpu.first_vertex == no_place) {
    return {};
  }
  auto rays = device.create_ray_mesh({
    .geometries = {{
      .vertices = vertices,
      .vertex_count = mesh.vertices,
      .vertex_stride = sizeof(Vertex),
      .vertex_offset = u64{mesh.gpu.first_vertex} * sizeof(Vertex),
      .indices = indices,
      .index_count = mesh.gpu.index_count[0],
      .index_offset = u64{mesh.gpu.first_index[0]} * 4,
    }},
    .compactable = true,
    .name = "Mesh for rays",
  });
  if (!rays) {
    return fail(rays.error());
  }
  mesh.rays = *rays;
  return {};
}

Result<Mesh> Renderer::create_mesh(const MeshDesc &desc)
{
  auto &impl = *impl_;
  auto levels = desc.levels;
  auto index_count = static_cast<u32>(desc.indices.size());
  if (levels.empty()) {
    levels = {{.index_count = index_count}};
  }
  auto vertex_count = desc.generated ? desc.generated : static_cast<u32>(desc.vertices.size());
  bool whole = !desc.generated ||
    (desc.vertices.empty() && desc.skin.empty() && desc.morphs.empty() && desc.radius >= 0);
  bool valid = vertex_count && whole && !desc.indices.empty() && levels.size() <= level_limit &&
    std::ranges::all_of(
      levels,
      [&](const MeshLevel &level) {
        return level.index_count && level.index_count % 3 == 0 && level.first_index <= index_count &&
          level.index_count <= index_count - level.first_index;
      }) &&
    std::ranges::all_of(
      desc.indices,
      [&](u32 index) {
        return index < vertex_count;
      }) &&
    (desc.skin.empty() || desc.skin.size() == vertex_count) && desc.morphs.size() % vertex_count == 0 &&
    desc.extra.size() % (u64{vertex_count} * 4) == 0;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }

  MeshObject mesh{.vertices = static_cast<u32>(desc.vertices.size()), .indices = index_count};
  mesh.skins = static_cast<u32>(desc.skin.size());
  mesh.morph_vertices = static_cast<u32>(desc.morphs.size());
  mesh.extras = static_cast<u32>(desc.extra.size() / 4);
  mesh.bounds = mesh_bounds(desc);
  auto indices = desc.indices;
  std::vector<u32> sorted;
  Meshlets meshlets;
  if (impl.options.meshlets && !desc.keep_order && !desc.generated) {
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
  mesh.gpu.vertex_count = vertex_count;
  if (desc.generated) {
    mesh.gpu.first_vertex = no_place;
  }
  mesh.gpu.first_extra = mesh.first_extra * 4;
  mesh.gpu.extra_stride = static_cast<u32>(desc.extra.size() / vertex_count);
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
  if (mesh.extras) {
    fill(impl.extras, std::span(reinterpret_cast<const u32 *>(desc.extra.data()), mesh.extras), mesh.first_extra);
  }
  if (mesh.meshlets) {
    fill(impl.meshlets, std::span<const GpuMeshlet>(meshlets.all), mesh.first_meshlet);
  }
  if (filled && impl.wants_rays) {
    filled = impl.make_rays(mesh);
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

Result<SkyCode> SkyCode::load(std::string_view name)
{
  auto picture = Shader::load("SkyPS" + std::string(name));
  auto cube = Shader::load("SkyCS" + std::string(name));
  if (!picture || !cube) {
    return fail(picture ? cube.error() : picture.error());
  }
  return SkyCode{std::move(*picture), std::move(*cube)};
}

namespace {

GraphicsPipelineDesc sky_picture(const SkyShaderDesc &desc)
{
  return {
    .vertex = embedded(ScreenVS),
    .pixel = desc.code.picture,
    .colors = {{light_format}, {motion_format}},
    .depth = depth_format,
    .depth_write = false,
    .cull = Cull::none,
    .name = desc.name,
  };
}

} // namespace

Result<SkyShader> Renderer::create_sky_shader(const SkyShaderDesc &desc)
{
  if (desc.size < 16 || desc.size > 4096) {
    return fail(Errc::invalid_argument);
  }
  auto &device = impl_->device;
  Result<void> result;
  auto keep = [&]<class T>(const Result<T> &made) {
    if (!made) {
      result = fail(made.error());
    }
    return made.value_or(T{});
  };
  auto size = std::bit_ceil(desc.size);
  SkyObject sky{
    .picture = keep(device.create_pipeline(sky_picture(desc))),
    .cube = keep(device.create_pipeline(ComputePipelineDesc{desc.code.cube, desc.name + ": light"})),
    .light = keep(device.create_texture({
      .kind = TextureKind::cube,
      .format = light_format,
      .width = size,
      .height = size,
      .layers = 6,
      // The blurriest level has 8 texels along each side.
      .mips = static_cast<u32>(std::bit_width(size)) - 3,
      .storage = true,
      .name = "Sky",
    })),
    .waves = keep(device.create_buffer({.size = 9 * 16, .stride = 16, .storage = true, .name = "Light of the sky"})),
  };
  auto handle = result ? impl_->skies.add(sky) : SkyShader{};
  if (!handle) {
    device.destroy(sky.picture);
    device.destroy(sky.cube);
    device.destroy(sky.light);
    device.destroy(sky.waves);
    return fail(result ? make_error_code(Errc::out_of_memory) : result.error());
  }
  return handle;
}

Result<void> Renderer::reload(SkyShader shader, const SkyShaderDesc &desc)
{
  auto *sky = impl_->skies.find(shader);
  require(sky, "This sky shader was destroyed or never existed");
  auto &device = impl_->device;
  return device.reload(sky->cube, ComputePipelineDesc{desc.code.cube, desc.name + ": light"}).and_then([&] {
    return device.reload(sky->picture, sky_picture(desc));
  });
}

void Renderer::destroy(SkyShader shader)
{
  SkyObject sky;
  if (impl_->skies.remove(shader, sky)) {
    impl_->device.destroy(sky.picture);
    impl_->device.destroy(sky.cube);
    impl_->device.destroy(sky.light);
    impl_->device.destroy(sky.waves);
  }
}

Result<LightProbes> Renderer::create_light_probes(const LightProbesDesc &desc)
{
  auto &device = impl_->device;
  auto &counts = desc.counts;
  auto count = u64{counts[0]} * counts[1] * counts[2];
  auto &m = desc.transform;
  Vec3 x{m[0], m[4], m[8]};
  Vec3 y{m[1], m[5], m[9]};
  Vec3 z{m[2], m[6], m[10]};
  auto volume = dot(x, cross(y, z));
  bool valid = count && std::ranges::max(counts) <= probe_limit && count <= probe_limit && volume != 0 &&
    desc.fade >= 0 && desc.reach > probe_near;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  Vec3 half_size{length(x), length(y), length(z)};
  auto columns = std::min(static_cast<u32>(count), probe_columns);
  auto rows = (static_cast<u32>(count) + columns - 1) / columns;
  Result<void> result;
  auto make = [&](Format format, u32 side, u32 texel_size, const char *name) {
    auto made = device.create_texture({
      .format = format,
      .width = columns * side,
      .height = rows * side,
      .storage = true,
      .name = desc.name + name,
    });
    if (!made) {
      result = fail(made.error());
      return Texture{};
    }
    std::vector<std::byte> nothing(std::size_t{columns} * side * rows * side * texel_size);
    if (auto cleared = device.upload(*made, nothing); !cleared) {
      result = cleared;
    }
    return *made;
  };
  auto apart = std::min({
    2 * half_size.x / static_cast<f32>(counts[0]),
    2 * half_size.y / static_cast<f32>(counts[1]),
    2 * half_size.z / static_cast<f32>(counts[2]),
  });
  LightProbesObject object{
    .desc = desc,
    .gpu =
      {
        .inverse = inverse(desc.transform),
        .transform = desc.transform,
        .counts = counts,
        .columns = columns,
        .half_size = half_size,
        .fade = desc.fade,
        .shift = std::min(apart * 0.2f, 0.3f),
      },
    .wanted = make(light_format, probe_light_side, 8, ": what they saw"),
    .light = make(light_format, probe_light_side, 8, ": light"),
    .distances = make(Format::rg16_float, probe_distance_side, 4, ": distances"),
    .looked = std::vector<u64>(static_cast<std::size_t>(count)),
  };
  LightProbes handle;
  if (result) {
    std::scoped_lock lock(impl_->mutex);
    handle = impl_->probes.add(object);
  }
  if (!handle) {
    impl_->forget(object);
    return fail(result ? make_error_code(Errc::out_of_memory) : result.error());
  }
  return handle;
}

f32 Renderer::filled(LightProbes probes)
{
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->probes.find(probes);
  require(object, "These light probes were destroyed or never existed");
  return static_cast<f32>(object->filled) / static_cast<f32>(object->looked.size());
}

void Renderer::destroy(LightProbes probes)
{
  std::scoped_lock lock(impl_->mutex);
  LightProbesObject object;
  if (impl_->probes.remove(probes, object)) {
    impl_->forget(object);
  }
}

Result<void> Renderer::change(const RendererOptions &options)
{
  auto &impl = *impl_;
  auto old = impl.options;
  bool same = options.target == old.target && options.vertex_limit == old.vertex_limit &&
    options.index_limit == old.index_limit && options.skin_limit == old.skin_limit &&
    options.morph_limit == old.morph_limit && options.extra_limit == old.extra_limit &&
    options.meshlets == old.meshlets;
  if (!same || !options.shadow_size || options.level_error <= 0) {
    return fail(Errc::invalid_argument);
  }
  impl.options = options;
  auto changed = impl.add_rays();
  bool maps = options.shadow_size != old.shadow_size || options.light_shadows != old.light_shadows ||
    options.light_shadow_size != old.light_shadow_size;
  if (changed && maps) {
    changed = impl.make_maps();
  }
  if (!changed) {
    impl.options = old;
    return changed;
  }
  impl.wants_rays = impl.uses_rays();
  if (options.antialiasing != old.antialiasing) {
    // Nobody kept the last pictures without it.
    impl.main_view.has_history = false;
    impl.views.each([](View, ViewState &state) {
      state.has_history = false;
    });
  }
  return {};
}

const RendererOptions &Renderer::options() const noexcept
{
  return impl_->options;
}

Result<Model> Renderer::create_model(const ModelDesc &desc)
{
  if (desc.parts.empty() || desc.fade < 0) {
    return fail(Errc::invalid_argument);
  }
  auto handle = impl_->models.add({.parts = {desc.parts.begin(), desc.parts.end()}, .fade = desc.fade});
  return handle ? Result<Model>(handle) : fail(Errc::out_of_memory);
}

Result<InstanceSet> Renderer::create_instance_set(const InstanceSetDesc &desc)
{
  auto &device = impl_->device;
  InstanceSetObject set{.buffer = desc.buffer, .count_buffer = desc.count, .count_place = desc.count_place};
  if (desc.buffer) {
    auto description = device.description(desc.buffer);
    if (description.stride != sizeof(SetInstance) || !desc.instances.empty() || desc.capacity) {
      return fail(Errc::invalid_argument);
    }
    set.capacity = static_cast<u32>(description.size / sizeof(SetInstance));
    set.count = set.capacity;
    if (desc.count) {
      auto counts = device.description(desc.count);
      if (counts.stride != sizeof(u32) || counts.size / sizeof(u32) <= desc.count_place) {
        return fail(Errc::invalid_argument);
      }
    }
  } else {
    set.count = static_cast<u32>(desc.instances.size());
    set.capacity = desc.capacity ? desc.capacity : set.count;
    if (!set.capacity || set.count > set.capacity || desc.count) {
      return fail(Errc::invalid_argument);
    }
    auto made = device.create_buffer(
      {.size = u64{set.capacity} * sizeof(SetInstance), .stride = sizeof(SetInstance), .name = desc.name});
    if (!made) {
      return fail(made.error());
    }
    set.buffer = *made;
    set.own = true;
    if (set.count) {
      if (auto filled = device.upload(set.buffer, std::as_bytes(desc.instances)); !filled) {
        device.destroy(set.buffer);
        return fail(filled.error());
      }
    }
  }
  auto buffer = set.buffer;
  auto own = set.own;
  auto handle = impl_->sets.add(std::move(set));
  if (!handle) {
    if (own) {
      device.destroy(buffer);
    }
    return fail(Errc::out_of_memory);
  }
  return handle;
}

void Renderer::update(InstanceSet set, u32 first, std::span<const SetInstance> instances)
{
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->sets.find(set);
  require(object, "This instance set was destroyed or never existed");
  require(object->own, "The program itself writes to its own buffer of an instance set");
  bool fits = first <= object->capacity && instances.size() <= object->capacity - first;
  require(fits, "More than the capacity of this instance set");
  if (!instances.empty()) {
    object->changes.push_back({first, static_cast<u32>(instances.size())});
    object->changed.insert(object->changed.end(), instances.begin(), instances.end());
    object->count = std::max(object->count, first + static_cast<u32>(instances.size()));
  }
}

void Renderer::resize(InstanceSet set, u32 count)
{
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->sets.find(set);
  require(object, "This instance set was destroyed or never existed");
  require(count <= object->capacity, "More than the capacity of this instance set");
  object->count = count;
}

void Renderer::destroy(Model model)
{
  std::scoped_lock lock(impl_->mutex);
  ModelObject object;
  impl_->models.remove(model, object);
}

void Renderer::destroy(InstanceSet set)
{
  std::scoped_lock lock(impl_->mutex);
  InstanceSetObject object;
  if (impl_->sets.remove(set, object) && object.own) {
    impl_->device.destroy(object.buffer);
  }
}

Result<SurfaceCode> SurfaceCode::load(std::string_view name)
{
  SurfaceCode out;
  auto text = std::string(name);

  struct Entry {
    Shader &shader;
    std::string file;
  };

  for (auto &entry : {
         Entry{out.vertex, "SurfaceVS" + text},
         Entry{out.cutout, "CutoutPS" + text},
         Entry{out.pixel, "SurfacePS" + text},
         Entry{out.traced, "SurfacePS" + text + "Traced"},
       }) {
    auto loaded = Shader::load(entry.file);
    if (!loaded) {
      return fail(loaded.error());
    }
    entry.shader = std::move(*loaded);
  }
  return out;
}

Result<SurfaceShader> Renderer::create_surface_shader(const SurfaceShaderDesc &desc)
{
  auto made = impl_->make_surface(desc.code, desc.name);
  if (!made) {
    return fail(made.error());
  }
  SurfaceObject object{.next = *made, .next_reach = desc.reach, .name = desc.name, .next_code = desc.code};
  impl_->settle(object);
  if (object.status == PipelineStatus::failed) {
    return fail(Errc::invalid_argument);
  }
  auto handle = impl_->surface_shaders.add(object);
  if (!handle) {
    impl_->forget(object.pipelines);
    impl_->forget(object.next);
    return fail(Errc::out_of_memory);
  }
  return handle;
}

Result<void> Renderer::reload(SurfaceShader shader, const SurfaceShaderDesc &desc)
{
  auto made = impl_->make_surface(desc.code, desc.name);
  if (!made) {
    return fail(made.error());
  }
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->surface_shaders.find(shader);
  require(object, "This surface shader was destroyed or never existed");
  impl_->forget(object->next);
  object->next = *made;
  object->next_reach = desc.reach;
  object->next_code = desc.code;
  object->name = desc.name;
  object->status = PipelineStatus::compiling;
  return {};
}

PipelineStatus Renderer::status(SurfaceShader shader)
{
  std::scoped_lock lock(impl_->mutex);
  auto *object = impl_->surface_shaders.find(shader);
  require(object, "This surface shader was destroyed or never existed");
  return object->status;
}

void Renderer::destroy(SurfaceShader shader)
{
  std::scoped_lock lock(impl_->mutex);
  SurfaceObject object;
  if (impl_->surface_shaders.remove(shader, object)) {
    impl_->forget(object.pipelines);
    impl_->forget(object.next);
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

Result<void> Renderer::reclaim()
{
  if (auto waited = impl_->device.wait_idle(); !waited) {
    return waited;
  }
  std::scoped_lock lock(impl_->mutex);
  for (auto &old : impl_->old_meshes) {
    impl_->device.destroy(old.mesh.rays);
    impl_->give_back(old.mesh);
  }
  impl_->old_meshes.clear();
  return {};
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
    u64{object->meshlets} * sizeof(GpuMeshlet) + u64{object->extras} * 4 + rays;
}

MeshPlace Renderer::place(Mesh mesh) const
{
  auto *object = impl_->meshes.find(mesh);
  require(object, "This mesh was destroyed or never existed");
  return {
    .vertices = impl_->vertices,
    .indices = impl_->indices,
    .extra = impl_->extras,
    .first_vertex = object->gpu.first_vertex,
    .first_index = object->gpu.first_index[0],
    .index_count = object->gpu.index_count[0],
    .first_extra = object->gpu.first_extra,
    .extra_stride = object->gpu.extra_stride,
  };
}

Result<View> Renderer::create_view(const ViewDesc &desc)
{
  auto view = impl_->views.add({.transparent = desc.transparent});
  return view ? Result<View>(view) : fail(Errc::out_of_memory);
}

void Renderer::destroy(View view)
{
  std::scoped_lock lock(impl_->mutex);
  ViewState state;
  if (impl_->views.remove(view, state)) {
    impl_->forget(state);
  }
}

RenderStats Renderer::stats(View view)
{
  std::scoped_lock lock(impl_->mutex);
  impl_->read_counts();
  return impl_->state_of(view).stats;
}

Result<void> Renderer::draw(Frame &frame, const Scene &scene, Texture target, View view_handle)
{
  auto &impl = *impl_;
  auto &state = impl.state_of(view_handle);
  auto &device = impl.device;
  require(scene.lights.size() <= light_limit, "A scene has more than 1024 lights");
  auto &description = device.description(target);
  require(description.format == impl.options.target, "The target has another format than the Renderer was made for");
  auto aspect = static_cast<f32>(description.width) / static_cast<f32>(description.height);
  auto scale = impl.options.antialiasing ? std::clamp(scene.render_scale, 0.25f, 1.0f) : 1.0f;
  // Steps of 8 pixels, so that a changing scale finds its textures again.
  auto scaled = [&](u32 size) {
    return scale < 1 ? std::min(size, (static_cast<u32>(static_cast<f32>(size) * scale) + 7) / 8 * 8) : size;
  };
  auto width = scaled(description.width);
  auto height = scaled(description.height);

  auto &scratch = impl.scratch;
  auto &meshes = fresh(scratch.meshes);
  auto &materials = fresh(scratch.materials);
  auto &surfaces = fresh(scratch.surfaces);
  /// The pipelines of each surface shader. That of Dazzle comes first.
  auto &shaders = fresh(scratch.shaders);
  shaders.push_back(impl.pipelines.standard);
  // Until all pipelines with rays are ready, those without them do.
  auto are_ready = [&](std::initializer_list<Pipeline> pipelines) {
    return std::ranges::all_of(pipelines, [&](Pipeline pipeline) {
      return pipeline && device.status(pipeline) == PipelineStatus::ready;
    });
  };
  auto with_rays = [&](const SurfacePipelines &shader) {
    auto &solid = shader.traced_surface;
    auto &blended = shader.traced_blended;
    return are_ready({solid[0], solid[1], blended[0], blended[1]});
  };
  bool ray_mirrors = impl.options.ray_traced_reflections && impl.uses_rays() && with_rays(shaders[0]) &&
    are_ready({impl.pipelines.traced_skin[0], impl.pipelines.traced_skin[1]});
  auto &material_constants = fresh(scratch.material_constants);
  std::vector<Mesh> unbuilt;
  {
    std::scoped_lock lock(impl.mutex);
    unbuilt.swap(impl.unbuilt);
    impl.frame_number = frame.number();
    impl.collect_meshes();
    impl.read_counts();
    impl.read_detail();
  }
  Result<void> rays_made;
  impl.meshes.each([&](Mesh handle, MeshObject &mesh) {
    meshes.resize(handle.index + 1);
    meshes[handle.index] = mesh.gpu;
    if (impl.uses_rays() && !mesh.rays && mesh.gpu.first_vertex != no_place && rays_made) {
      rays_made = impl.make_rays(mesh);
      unbuilt.push_back(handle);
    }
  });
  if (!rays_made) {
    return rays_made;
  }
  {
    std::scoped_lock lock(impl.mutex);
    /// The place of each surface shader among those above, and how far it moves vertices.
    auto &shader_places = fresh(scratch.shader_places);
    impl.surface_shaders.each([&](SurfaceShader handle, SurfaceObject &shader) {
      impl.settle(shader);
      shader_places.resize(handle.index + 1);
      if (shader.pipelines.depth[0]) {
        shader_places[handle.index] = {static_cast<u32>(shaders.size()), shader.reach};
        shaders.push_back(shader.pipelines);
      }
    });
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
      u32 shader = 0;
      if (material.shader) {
        require(impl.surface_shaders.find(material.shader), "A material names a surface shader that was destroyed");
        std::tie(shader, gpu.reach) = shader_places[material.shader.index];
      }
      gpu.bucket = shader * draw_kinds + draw_kind(gpu.flags);
      if (!material.constants.empty()) {
        gpu.constants = static_cast<u32>(material_constants.size());
        material_constants.insert(material_constants.end(), material.constants.begin(), material.constants.end());
        material_constants.resize((material_constants.size() + 15) / 16 * 16);
      }
    });
  }

  if (ray_mirrors) {
    for (auto &shader : shaders) {
      if (with_rays(shader)) {
        shader.surface = shader.traced_surface;
        shader.blended = shader.traced_blended;
      }
    }
  }

  // Blended instances come last, from far to near. The GPU picks among the others.
  auto &instances = fresh(scratch.instances);

  auto &blended = fresh(scratch.blended);
  auto &joints = fresh(scratch.joints);
  auto &morph_weights = fresh(scratch.morph_weights);
  auto &rays = fresh(scratch.rays);
  auto &pose_jobs = fresh(scratch.pose_jobs);
  /// What shaders read when a ray hits something.
  Uses ray_uses;
  instances.reserve(scene.instances.size());
  auto bucket_count = static_cast<u32>(shaders.size()) * draw_kinds;
  /// For each bucket the instances in it, and the jobs for all of their meshlets.
  auto &bucket_instances = fresh(scratch.bucket_instances);
  bucket_instances.resize(bucket_count);
  auto &bucket_looks = fresh(scratch.bucket_looks);
  bucket_looks.resize(bucket_count);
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
    if (out.joints != no_place || out.morph_count) {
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
      .joints = no_place,
      .last_joints = no_place,
      .morph_weights = no_place,
      .morph_count = static_cast<u32>(std::min(mesh->bounds.morphs.size(), instance.morph_weights.size())),
      .posed = no_index,
      .values = instance.values,
      .moves = posed || instance.last_transform.value_or(instance.transform) != instance.transform,
    };
    out.moves = out.moves || out.morph_count;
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
    auto bucket = materials[out.material].bucket;
    skin = skin || (bucket < draw_kinds && materials[out.material].scatter != Vec3{});
    ++bucket_instances[bucket];
    if (!posed && !out.morph_count) {
      bucket_looks[bucket] += mesh->jobs;
    }
    instances.push_back(out);
  }
  auto count = static_cast<u32>(instances.size());

  // What instance sets show. None of this looks at single things.
  auto &sets = fresh(scratch.sets);
  auto &models = fresh(scratch.models);
  auto &parts = fresh(scratch.parts);
  auto &set_draws = fresh(scratch.set_draws);
  auto &set_buckets = scratch.set_buckets;
  fresh(set_buckets.places).resize(shaders.size() * draw_kinds + 1);
  set_buckets.draw_count = 0;
  Uses set_uses;
  auto &set_changes = fresh(scratch.set_changes);
  auto &set_changed = fresh(scratch.set_changed);
  u32 group_count = 0;
  u32 set_limit = 0;
  if (!scene.sets.empty()) {
    u64 things = 0;
    {
      std::scoped_lock lock(impl.mutex);
      for (auto handle : scene.sets) {
        auto *set = impl.sets.find(handle);
        require(set, "A scene names an instance set that was destroyed or never existed");
        for (auto &change : set->changes) {
          set_changes.emplace_back(set->buffer, change);
        }
        set_changed.insert(set_changed.end(), set->changed.begin(), set->changed.end());
        set->changes.clear();
        set->changed.clear();
        if (!set->count) {
          continue;
        }
        sets.push_back({
          .instances = device.sampled(set->buffer),
          .counts = set->count_buffer ? device.sampled(set->count_buffer) : no_index,
          .count_place = set->count_place,
          .limit = set->count,
          .first_group = group_count,
        });
        set_uses.emplace_back(set->buffer, Access::sampled);
        if (set->count_buffer) {
          set_uses.emplace_back(set->count_buffer, Access::sampled);
        }
        group_count += (set->count + set_group - 1) / set_group;
        things += set->count;
      }
    }

    auto &all_draws = fresh(scratch.all_draws);
    u32 most_parts = 0;
    // A level may stray by more the farther away it is.
    auto level_scale = camera_view(scene.camera, aspect).projection.y * static_cast<f32>(height) / 2 /
      impl.options.level_error;
    impl.models.each([&](Model handle, const ModelObject &model) {
      models.resize(handle.index + 1);
      auto &gpu = models[handle.index];
      gpu.first_part = static_cast<u32>(parts.size());
      for (auto &part : model.parts) {
        auto *mesh = impl.meshes.find(part.mesh);
        bool exists = mesh && impl.materials.find(part.material) && part.mesh.index < meshes.size() &&
          part.material.index < materials.size();
        require(exists, "A model names a mesh or material that was destroyed");
        auto &material = materials[part.material.index];
        require(!(material.flags & blended_flag), "A model has a blended material");
        auto &ball = mesh->bounds.whole;
        gpu.radius = std::max(gpu.radius, length(ball.center) + ball.radius);
        auto shader = material.bucket / draw_kinds;
        auto kind = material.bucket % draw_kinds;
        skin = skin || (!shader && material.scatter != Vec3{});
        for (u32 level = 0; level < mesh->gpu.level_count; ++level) {
          auto edge = [&](u32 number) {
            return mesh->gpu.error[number] * level_scale + ball.radius;
          };
          constexpr f32 never = 1e9f;
          GpuPart out{
            .mesh = part.mesh.index,
            .material = part.material.index,
            .near_distance = level ? edge(level) : 0,
            .far_distance = level + 1 < mesh->gpu.level_count ? edge(level + 1) : never,
            .fade = model.fade,
            .shadows = part.shadows,
          };
          out.near_distance = std::max(out.near_distance, part.near_distance);
          out.far_distance = std::min(out.far_distance, part.far_distance > 0 ? part.far_distance : never);
          if (out.near_distance >= out.far_distance) {
            continue;
          }
          GpuSetDraw triangles{mesh->gpu.first_index[level], mesh->gpu.index_count[level]};
          auto place = static_cast<u32>(parts.size());
          all_draws.push_back({material.bucket, place, false, triangles});
          if (kind != 1) {
            all_draws.push_back({shader * draw_kinds + (kind ? 1 : 2), place, true, triangles});
          }
          parts.push_back(out);
        }
      }
      gpu.part_count = static_cast<u32>(parts.size()) - gpu.first_part;
      most_parts = std::max(most_parts, gpu.part_count);
    });
    // In the order in which they came, within each bucket.
    std::ranges::sort(all_draws, {}, [](const SetDraw &draw) {
      return u64{draw.bucket} << 32 | draw.part * 2 | (draw.fading ? 1 : 0);
    });
    for (auto &draw : all_draws) {
      auto place = static_cast<u32>(set_draws.size());
      auto &part = parts[draw.part];
      (draw.fading ? part.fading_draw : part.draw) = place;
      if (materials[part.material].bucket % draw_kinds == 1) {
        part.fading_draw = place;
      }
      set_draws.push_back(draw.gpu);
      ++set_buckets.places[draw.bucket + 1];
    }
    std::partial_sum(set_buckets.places.begin(), set_buckets.places.end(), set_buckets.places.begin());
    set_buckets.draw_count = static_cast<u32>(set_draws.size());
    set_limit = static_cast<u32>(std::min<u64>(impl.options.set_limit, things * most_parts));
    if (!set_limit) {
      group_count = 0;
    }
  }
  /// Whether anything can hide things or cast shadows.
  bool solid = count || group_count;
  std::ranges::stable_sort(blended, std::ranges::greater{}, [](const auto &entry) {
    return entry.distance;
  });
  for (auto &entry : blended) {
    if (auto added = add_ray(entry.gpu, *entry.source); !added) {
      return added;
    }
    instances.push_back(entry.gpu);
  }

  auto &lights = fresh(scratch.lights);
  auto &light_views = fresh(scratch.light_views);
  auto &light_eyes = fresh(scratch.light_eyes);
  for (auto &light : scene.lights) {
    bool spot = light.outer_angle > 0;
    auto outer = std::cos(light.outer_angle);
    auto first_view = static_cast<u32>(light_views.size());
    bool shadowed = light.shadows && solid && first_view + (spot ? 1 : 6) <= impl.options.light_shadows;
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
      .shadow = shadowed ? first_view : no_place,
      .point_light = !spot,
    });
  }
  auto camera = camera_view(scene.camera, aspect);
  auto &decals = fresh(scratch.decals);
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
    auto radius = length(x) + length(y) + length(z);
    bool outside = std::ranges::any_of(camera.planes, [&](Vec4 plane) {
      return plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w < -radius;
    });
    if (outside) {
      continue;
    }
    decals.push_back({
      .inverse = inverse(m),
      .color = decal.color,
      .center = center,
      .radius = radius,
      .from = normalize(z),
      .color_map = decal.color_map ? device.sampled(decal.color_map) : no_index,
      .roughness = decal.roughness,
      .metalness = decal.metalness,
      .normal_map = decal.normal_map ? device.sampled(decal.normal_map) : no_index,
      .emission_map = decal.emission_map ? device.sampled(decal.emission_map) : no_index,
      .emission = decal.emission,
    });
  }
  if (decals.size() > decal_limit) {
    // Leave out the farthest ones, and keep the others in their order.
    auto distance = [&](const GpuDecal &decal) {
      return length(decal.center - scene.camera.position) - decal.radius;
    };
    auto &distances = fresh(scratch.distances);
    distances.resize(decals.size());
    std::ranges::transform(decals, distances.begin(), distance);
    std::ranges::nth_element(distances, distances.begin() + decal_limit);
    std::erase_if(decals, [&](const GpuDecal &decal) {
      return distance(decal) >= distances[decal_limit];
    });
  }
  auto &particles = fresh(scratch.particles);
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
  auto &emitters = fresh(scratch.emitters);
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

  // Light probes. Some of them look around in this picture, and each of those draws lists of its own after all others.
  require(scene.probes.size() <= probes_limit, "A scene has more than 32 boxes of light probes");
  auto &probe_boxes = fresh(scratch.probe_boxes);
  auto &probe_objects = fresh(scratch.probe_objects);
  auto &looks_around = fresh(scratch.looks_around);
  auto &unsettled = fresh(scratch.unsettled);
  Uses probe_uses;
  if (!scene.probes.empty()) {
    std::scoped_lock lock(impl.mutex);
    auto rate = std::min(impl.options.probe_rate, probe_rate_limit);
    // Once for all pictures of a frame.
    bool looks = impl.probe_frame != frame.number() || !impl.probe_looks;
    for (auto handle : scene.probes) {
      auto *object = impl.probes.find(handle);
      require(object, "A scene names light probes that were destroyed or never existed");
      auto gpu = object->gpu;
      gpu.light = device.sampled(object->light);
      gpu.distances = device.sampled(object->distances);
      probe_boxes.push_back(gpu);
      probe_uses.emplace_back(object->light, Access::sampled);
      probe_uses.emplace_back(object->distances, Access::sampled);
      for (u32 i = 0; looks && rate && i < object->looked.size(); ++i) {
        looks_around.push_back({probe_objects.size(), i, probe_position(gpu, i), object->looked[i]});
      }
      probe_objects.push_back(object);
    }
    if (looks && rate) {
      impl.probe_frame = frame.number();
      ++impl.probe_looks;
      auto sooner = [&](const Look &a, const Look &b) {
        if (a.looked || b.looked) {
          return a.looked < b.looked;
        }
        return length(a.position - scene.camera.position) < length(b.position - scene.camera.position);
      };
      auto chosen = std::min<std::size_t>(rate, looks_around.size());
      std::ranges::partial_sort(looks_around, looks_around.begin() + static_cast<std::ptrdiff_t>(chosen), sooner);
      looks_around.resize(chosen);
      for (auto &look : looks_around) {
        auto &object = *probe_objects[look.box];
        object.filled += !look.looked;
        object.looked[look.number] = impl.probe_looks;
        object.settles = 3;
      }
    }
    for (auto *object : probe_objects) {
      if (looks && object->settles > 0) {
        object->settles -= std::max(scene.seconds, 0.0f);
        unsettled.push_back(object);
      }
    }
  }
  if (!looks_around.empty()) {
    if (auto made = impl.make_probe_shadow(); !made) {
      return made;
    }
  }
  auto first_probe_view = last_view + 1;
  auto view_count = first_probe_view + static_cast<u32>(looks_around.size()) * probe_lists;
  // The second look takes up what is left of each job of the first one, and may add as many of its own.
  auto all_looks = std::accumulate(bucket_looks.begin(), bucket_looks.end(), u64{0});
  auto job_limit = static_cast<u32>(std::min<u64>(all_looks, impl.options.meshlet_limit / meshlet_group));
  /// Where each bucket begins in a view that takes up so many jobs.
  auto places_for = [&](u32 room, std::vector<u32> &places) -> const std::vector<u32> & {
    places.assign(1, 0);
    for (u32 i = 0; i < bucket_count; ++i) {
      auto divided = static_cast<u32>(std::min<u64>(bucket_looks[i], room)) * job_draws;
      places.push_back(places.back() + bucket_instances[i] + divided);
    }
    return places;
  };
  auto &places = places_for(job_limit, scratch.places);
  auto &last_places = places_for(job_limit * 2, scratch.last_places);
  // Probes draw whole instances.
  auto &probe_places = places_for(0, scratch.probe_places);
  auto buckets = [&](u32 view) {
    if (view >= first_probe_view) {
      auto first = last_view * places.back() + last_places.back() + (view - first_probe_view) * probe_places.back();
      return Buckets{first, probe_places};
    }
    return Buckets{view * places.back(), view == last_view ? last_places : places};
  };
  auto draw_limit = buckets(view_count).first;
  if (auto reserved = impl.reserve_numbers(static_cast<u32>(instances.size())); !reserved) {
    return reserved;
  }
  if (auto reserved = impl.reserve_arguments(
        std::max(count, 1u),
        std::max(draw_limit, 1u),
        job_limit * (last_view + 1),
        view_count * bucket_count);
    !reserved) {
    return reserved;
  }

  if (group_count) {
    auto reserved = impl.reserve_sets(
      set_limit * (last_view + 1) + probe_set_limit * (view_count - first_probe_view),
      set_buckets.draw_count * view_count,
      group_count);
    if (!reserved) {
      return reserved;
    }
  }
  if (auto remembered = impl.remember_size(state, description.width, description.height); !remembered) {
    return remembered;
  }
  bool continues = state.has_history && !scene.cut;
  auto target_size = Vec2{static_cast<f32>(width), static_cast<f32>(height)};
  auto output_size = Vec2{static_cast<f32>(description.width), static_cast<f32>(description.height)};
  ++state.step;
  Vec2 jitter;
  if (impl.options.antialiasing) {
    // Every finished pixel needs about eight samples, and a smaller picture has fewer of them.
    auto pixels = output_size.x * output_size.y / (target_size.x * target_size.y);
    auto place = state.step % static_cast<u32>(std::ceil(8 * pixels)) + 1;
    jitter = {(halton(place, 2) * 2 - 1) / target_size.x, (halton(place, 3) * 2 - 1) / target_size.y};
  }
  auto &light_pipelines = impl.pipelines;
  bool traces = impl.traces() && count &&
    are_ready({light_pipelines.bounce, light_pipelines.gather, light_pipelines.spread});
  bool uses_rays = impl.uses_rays() && !rays.empty();
  std::array<Texture, 2> rooms;
  for (auto &room : rooms) {
    if (traces) {
      auto made = frame.temporary(impl.device.description(state.bounced[0]));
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
  SkyObject *own_sky = nullptr;
  if (scene.sky.shader) {
    own_sky = impl.skies.find(scene.sky.shader);
    require(own_sky, "A sky names a shader that was destroyed or never existed");
    if (!are_ready({own_sky->picture, own_sky->cube})) {
      own_sky = nullptr;
    }
  }
  if (scene.sky.environment && !own_sky) {
    environment = impl.environments.find(scene.sky.environment);
    require(environment, "A sky names an environment that was destroyed or never existed");
    if (auto prepared = impl.prepare(frame, *environment); !prepared) {
      return prepared;
    }
  }
  // Nothing stands behind things on a transparent background.
  bool cloudy = scene.clouds.cover > 0 && !state.transparent;
  /// The cube with the light of the sky, if it does not come from three colours, and what reads it.
  auto sky_cube = own_sky ? own_sky->light : environment ? environment->cube : Texture{};
  Uses sky_uses;
  if (sky_cube) {
    sky_uses.emplace_back(sky_cube, Access::sampled);
  }
  if (own_sky) {
    sky_uses.emplace_back(own_sky->waves, Access::sampled);
  }
  ray_uses.insert(ray_uses.end(), sky_uses.begin(), sky_uses.end());
  bool cloud_volume = cloudy && (!blended.empty() || !particles.empty() || !emitters.empty());
  if (cloudy) {
    if (auto prepared = impl.prepare_clouds(frame, state, description.width, description.height); !prepared) {
      return prepared;
    }
  }
  bool hazy = impl.options.volumetric_fog && scene.fog.density > 0 && scene.fog.reach > 0;
  if (hazy) {
    if (auto prepared = impl.prepare_fog(state); !prepared) {
      return prepared;
    }
  } else {
    // It takes much memory, and may be gone for long.
    for (auto &texture : state.fog) {
      device.destroy(texture);
      texture = {};
    }
  }
  auto past = state.history[state.step % 2];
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
  bool shadows = scene.sun.shadows && solid;
  auto listed = [&]<class T>(const std::vector<T> &elements) {
    return elements.empty() ? no_index : frame.structured(std::span<const T>(elements));
  };
  auto &light_matrices = fresh(scratch.light_matrices);
  for (auto &view : light_views) {
    light_matrices.push_back(view.view_projection);
  }
  auto places_index = listed(places);
  auto last_places_index = listed(last_places);
  auto probe_places_index = looks_around.empty() ? no_index : listed(probe_places);
  bool knows_last = continues && state.last_constants.size() == scene.constants.size();
  auto program = frame.raw(scene.constants);
  auto last_program = knows_last ? frame.raw(state.last_constants) : program;
  state.last_constants.assign(scene.constants.begin(), scene.constants.end());
  auto material_count = static_cast<u32>(materials.size());
  bool measures = impl.options.measure_detail && material_count;
  if (measures) {
    if (auto reserved = impl.reserve_detail(material_count); !reserved) {
      return reserved;
    }
    auto pass = frame.copy({.name = "Reset detail", .uses = {{impl.detail_buffer, Access::copy_destination}}});
    std::span nothing = scratch.zeros<u32>(material_count);
    pass.write(impl.detail_buffer, std::as_bytes(nothing));
  }
  auto passes_at = [&](Stage stage) {
    return std::ranges::any_of(scene.passes, [&](const ScenePass &pass) {
      return pass.stage == stage && pass.record;
    });
  };
  bool copies = passes_at(Stage::after_surfaces) || (scene.refraction && !blended.empty());
  Result<Texture> solid_light = Texture{};
  Result<Texture> solid_depth = Texture{};
  if (copies) {
    solid_light = frame.temporary(
      {.format = light_format, .width = width, .height = height, .target = true, .name = "Solid light"});
    solid_depth = frame.temporary({.format = depth_format, .width = width, .height = height, .name = "Solid depth"});
    if (!solid_light || !solid_depth) {
      return fail(solid_light ? solid_depth.error() : solid_light.error());
    }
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
    .last_view_projection = continues ? state.last_view_projection : camera.view_projection,
    .jitter = jitter,
    .step = state.step,
    .occlusion = *occlusion ? device.sampled(*occlusion) : no_index,
    .auto_exposure = impl.options.automatic_exposure ? device.sampled(state.exposure) : no_index,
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
    .hdr = impl.options.tone_mapping ? static_cast<u32>(impl.options.color_space) : 3,
    .paper_nits = impl.options.paper_nits,
    .maximum_nits = std::max(impl.options.maximum_nits, impl.options.paper_nits),
    .decals = listed(decals),
    .decal_count = static_cast<u32>(decals.size()),
    .mip_bias = std::log2(target_size.y / output_size.y),
    .output_size = output_size,
    .environment = sky_cube ? device.sampled(sky_cube) : no_index,
    .environment_levels = sky_cube ? static_cast<f32>(device.description(sky_cube).mips) : 0,
    .environment_turn = own_sky ? Vec2{1, 0}
                                : Vec2{std::cos(scene.sky.environment_turn), std::sin(scene.sky.environment_turn)},
    .environment_strength = own_sky ? 1 : scene.sky.environment_strength,
    .last_light = looks_back ? device.sampled(past) : no_index,
    .scene_depth = device.sampled(*depth),
    .bounced = traces ? device.sampled(rooms[1]) : no_index,
    .bounce_guide = traces ? device.sampled(state.guides[state.step % 2]) : no_index,
    .indices = device.sampled(impl.indices),
    .ray_scene = uses_rays ? device.sampled(impl.ray_scene) : no_index,
    .last_guide = traces && continues ? device.sampled(state.guides[1 - state.step % 2]) : no_index,
    .mirrors = reflects,
    .clouds = cloud_volume ? device.sampled(impl.cloud_volume) : no_index,
    .detail = measures ? device.storage(impl.detail_buffer) : no_index,
    .cloud_shadow = cloud_center ? device.sampled(impl.cloud_shadow) : no_index,
    .cloud_center = cloud_center.value_or(Vec2{}),
    .cloud_reach = cloud_shadow_reach,
    .cloud_bottom = scene.clouds.bottom,
    .cloud_darkness = std::clamp(scene.clouds.shadows, 0.0f, 1.0f),
    .cloud_top = cloud_top(scene.clouds),
    .program = program,
    .last_program = last_program,
    .program_materials = frame.raw(material_constants),
    .extras = device.sampled(impl.extras),
    .sets = listed(sets),
    .parts = listed(parts),
    .transparent = state.transparent,
    .sky_waves = own_sky ? device.sampled(own_sky->waves) : no_index,
    .fog_sky = std::clamp(scene.fog.sky, 0.0f, 1.0f),
    .solid_light = copies ? device.sampled(*solid_light) : no_index,
    .solid_depth = copies ? device.sampled(*solid_depth) : no_index,
    .contact = impl.options.contact_shadows && shadows ? std::max(scene.sun.contact_distance, 0.0f) : 0,
    .fog_sides = scene.fog.sun_sides,
    .fog_lamps = std::max(scene.fog.lamps, 0.0f),
    .fog_volume = hazy ? device.sampled(impl.fog_volume) : no_index,
    .fog_reach = std::max(scene.fog.reach, 1e-3f),
    .probes = listed(probe_boxes),
    .probe_count = static_cast<u32>(probe_boxes.size()),
    .environment_waves = environment ? environment->waves : decltype(EnvironmentObject::waves){},
  };
  state.last_view_projection = camera.view_projection;
  state.has_history = true;
  for (u32 i = 0; i < cascade_count; ++i) {
    data.cascades[i] = cascades[i].matrix;
    data.cascade_texels[i] = cascades[i].texel;
    data.cascade_ends[i] = cascades[i].end;
  }
  auto frame_data = frame.uniforms(data);
  if (own_sky) {
    if (auto lit = impl.light_sky(frame, *own_sky, frame_data); !lit) {
      return lit;
    }
  }
  if (uses_rays) {
    impl.pose_meshes(frame, pose_jobs, frame_data);
    impl.build_rays(frame, rays);
  }

  // The jobs of one view may become draws of another.
  auto constants_for = [&](u32 view, u32 job_view, bool writes) {
    if (view >= first_probe_view) {
      return CullConstants{
        .count = count,
        .arguments = device.storage(impl.arguments),
        .counts = device.storage(impl.counts),
        .view = view,
        .first_argument = buckets(view).first,
        .buckets = probe_places_index,
        .meshlets = no_index,
        .jobs = no_index,
        .dispatches = no_index,
        .draws = device.storage(impl.draw_counts),
        .bucket_count = bucket_count,
      };
    }
    return CullConstants{
      .count = count,
      .arguments = device.storage(impl.arguments),
      .counts = device.storage(impl.counts),
      .view = view,
      .first_argument = buckets(view).first,
      .buckets = view == last_view ? last_places_index : places_index,
      .meshlets = job_limit ? device.sampled(impl.meshlets) : no_index,
      .jobs = job_limit ? device.storage(impl.jobs) : no_index,
      .first_job = job_view * job_limit,
      .job_limit = job_limit,
      .dispatches = writes ? device.storage(impl.dispatches) : no_index,
      .draws = device.storage(impl.draw_counts),
      .bucket_count = bucket_count,
    };
  };
  auto set = [&](ComputePass &pass, CullView settings) {
    if (!settings.level_scale) {
      settings.level_scale = camera.projection.y * static_cast<f32>(height) / 2 / impl.options.level_error;
    }
    // Valid even for views that never look at them. See view.hlsli.
    settings.pyramid = device.sampled(state.pyramid);
    if (!settings.mode) {
      settings.hidden = device.storage(impl.hidden);
    }
    settings.pyramid_size = {static_cast<f32>(state.pyramid_desc.width), static_cast<f32>(state.pyramid_desc.height)};
    pass.uniforms(2, settings);
  };
  auto cull = [&](ComputePass &pass, u32 view, const CullView &settings) {
    if (!count) {
      return;
    }
    set(pass, settings);
    pass.constants(constants_for(view, view, true));
    pass.dispatch((count + 63) / 64);
  };
  auto divide = [&](ComputePass &pass, u32 view, u32 job_view, const CullView &settings) {
    set(pass, settings);
    pass.constants(constants_for(view, job_view, false));
    pass.dispatch_indirect(impl.dispatches, job_view * sizeof(DispatchArguments));
  };
  if (!set_changes.empty()) {
    Uses uses;
    for (auto &[buffer, change] : set_changes) {
      if (uses.empty() || uses.back().buffer != buffer) {
        uses.emplace_back(buffer, Access::copy_destination);
      }
    }
    auto pass = frame.copy({.name = "Change sets", .uses = uses});
    std::span<const SetInstance> values(set_changed);
    for (auto &[buffer, change] : set_changes) {
      pass.write(buffer, std::as_bytes(values.first(change.count)), u64{change.first} * sizeof(SetInstance));
      values = values.subspan(change.count);
    }
  }
  auto models_index = group_count ? listed(models) : no_index;
  auto set_draws_index = group_count ? listed(set_draws) : no_index;
  auto set_constants = [&](u32 view) {
    bool probe = view >= first_probe_view;
    return SetConstants{
      .view = view,
      .set_count = static_cast<u32>(sets.size()),
      .models = models_index,
      .draws = set_draws_index,
      .draw_count = set_buckets.draw_count,
      .limit = probe ? probe_set_limit : set_limit,
      .found = device.storage(impl.found),
      .sorted = device.storage(impl.sorted),
      .places = device.storage(impl.set_places),
      .counts = device.storage(impl.set_counts),
      .arguments = device.storage(impl.set_arguments),
      .dispatches = device.storage(impl.set_dispatches),
      .totals = device.storage(impl.counts),
      .first = probe ? first_probe_view * set_limit + (view - first_probe_view) * probe_set_limit : view * set_limit,
    };
  };
  // Find what some views show of all sets, and turn it into draws.
  auto find_in_sets = [&](
                        u32 first_view,
                        std::span<const CullView> looks,
                        auto &&wanted,
                        bool looks_at_pyramid,
                        std::span<const u64> frames = {}) {
    auto uses = set_uses;
    for (auto buffer : {impl.found, impl.set_places, impl.set_counts, impl.set_hidden}) {
      uses.emplace_back(buffer, Access::storage);
    }
    if (looks_at_pyramid) {
      uses.emplace_back(state.pyramid, Access::sampled);
    }
    {
      auto pass = frame.compute({.name = "Find in sets", .uses = uses});
      pass.bind(impl.pipelines.find);
      pass.uniforms(1, frame_data);
      for (u32 i = 0; i < looks.size(); ++i) {
        if (!wanted(first_view + i)) {
          continue;
        }
        auto look = looks[i];
        if (look.mode) {
          look.hidden = device.storage(impl.set_hidden);
        }
        set(pass, look);
        if (!frames.empty()) {
          pass.uniforms(1, frames[i]);
        }
        for (u32 first = 0; first < group_count; first += group_limit) {
          auto constants = set_constants(first_view + i);
          constants.first_group = first;
          constants.group_count = std::min(group_count - first, group_limit);
          pass.constants(constants);
          pass.dispatch(constants.group_count);
        }
      }
    }
    {
      auto pass = frame.compute({
        .name = "Arrange sets",
        .uses =
          {
            {impl.set_places, Access::storage},
            {impl.set_counts, Access::storage},
            {impl.set_arguments, Access::storage},
            {impl.set_dispatches, Access::storage},
            {impl.counts, Access::storage},
          },
      });
      pass.bind(impl.pipelines.arrange);
      pass.constants(set_constants(first_view));
      pass.dispatch(static_cast<u32>(looks.size()));
    }
    auto pass = frame.compute({
      .name = "Sort sets",
      .uses =
        {
          {impl.found, Access::storage},
          {impl.sorted, Access::storage},
          {impl.set_places, Access::storage},
          {impl.set_counts, Access::storage},
          {impl.set_dispatches, Access::indirect},
        },
    });
    pass.bind(impl.pipelines.sort);
    pass.uniforms(1, frame_data);
    for (u32 i = 0; i < looks.size(); ++i) {
      if (wanted(first_view + i)) {
        pass.constants(set_constants(first_view + i));
        pass.dispatch_indirect(impl.set_dispatches, (first_view + i) * sizeof(DispatchArguments));
      }
    }
  };
  auto eye = scene.camera.position;
  if (solid) {
    if (group_count) {
      auto pass = frame.copy({
        .name = "Reset sets",
        .uses = {{impl.set_counts, Access::copy_destination}, {impl.set_places, Access::copy_destination}},
      });
      auto nothing = scratch.zeros<u32>(view_count * std::max(set_buckets.draw_count, 1u));
      pass.write(impl.set_places, std::as_bytes(nothing));
      pass.write(impl.set_counts, std::as_bytes(nothing.first(view_count)));
    }
    {
      auto pass = frame.copy({
        .name = "Reset draws",
        .uses =
          {
            {impl.counts, Access::copy_destination},
            {impl.draw_counts, Access::copy_destination},
            {impl.dispatches, Access::copy_destination},
          },
      });
      pass.write(impl.draw_counts, std::as_bytes(scratch.zeros<u32>(view_count * bucket_count)));
      pass.write(impl.counts, std::as_bytes(scratch.zeros<DrawCounts>(impl.view_limit())));
      fresh(scratch.dispatches).resize(impl.view_limit());
      pass.write(impl.dispatches, std::as_bytes(std::span(scratch.dispatches)));
    }
    auto &views = fresh(scratch.views);
    views.push_back({
      .planes = camera.planes,
      .mode = 1,
      .hidden = device.storage(impl.hidden),
      .pyramid_view = state.last_camera.view,
      .eye = {eye.x, eye.y, eye.z, 1},
      .pyramid_projection = state.last_camera.projection,
      .pyramid_near = state.last_near,
      .has_pyramid = continues,
    });
    for (auto &cascade : cascades) {
      views.push_back({
        .planes = cascade.planes,
        .eye = {sun.x, sun.y, sun.z, 0},
        // Where a pixel of the picture covers half a texel.
        .coarse = cascade.texel * camera.projection.y * static_cast<f32>(height) / 4,
      });
    }
    for (std::size_t i = 0; i < light_views.size(); ++i) {
      views.push_back({.planes = light_views[i].planes, .eye = light_eyes[i]});
    }
    auto wanted = [&](u32 view) {
      return shadows || view == 0 || view >= sun_views;
    };
    auto for_each_view = [&](auto &&look) {
      for (u32 i = 0; i < views.size(); ++i) {
        if (wanted(i)) {
          look(i, views[i]);
        }
      }
    };
    Uses uses{
      {impl.arguments, Access::storage},
      {impl.counts, Access::storage},
      {impl.draw_counts, Access::storage},
    };
    if (continues) {
      uses.emplace_back(state.pyramid, Access::sampled);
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
    if (group_count) {
      find_in_sets(0, views, wanted, continues);
    }
  }
  if (!lights.empty() || !decals.empty()) {
    auto pass = frame.compute({.name = "Light clusters", .uses = {{impl.clusters, Access::storage}}});
    pass.bind(impl.pipelines.clusters);
    pass.uniforms(1, frame_data);
    pass.constants(device.storage(impl.clusters));
    pass.dispatch(cluster_grid[0] / 4, cluster_grid[1] / 3, cluster_grid[2] / 4);
  }

  Uses draws(scene.uses.begin(), scene.uses.end());
  if (solid) {
    draws.emplace_back(impl.arguments, Access::indirect);
    draws.emplace_back(impl.draw_counts, Access::indirect);
  }
  if (group_count) {
    draws.insert(draws.end(), set_uses.begin(), set_uses.end());
    draws.emplace_back(impl.sorted, Access::vertices);
    draws.emplace_back(impl.set_arguments, Access::indirect);
  }
  /// Draw one list with the pipelines that each surface shader has for this.
  auto draw_with = [&](RenderPass &pass, const DrawPipelines &kinds, u32 shader, u32 view, u32 list) {
    impl.draw_instances(pass, kinds, shader, view, list, buckets(list), frame_data);
    if (group_count) {
      impl.draw_sets(pass, kinds, shader, view, list, set_buckets, frame_data);
    }
  };
  // Once depth is known, holes no longer matter.
  auto both_sides = [](const std::array<Pipeline, 2> &pair) {
    return DrawPipelines{pair[0], pair[1], pair[0], pair[1]};
  };
  auto draw_list = [&](RenderPass &pass, DrawPipelines SurfacePipelines::*kinds, u32 view, u32 list) {
    for (u32 i = 0; i < shaders.size(); ++i) {
      draw_with(pass, shaders[i].*kinds, i, view, list);
    }
  };
  for (u32 i = 0; shadows && i < cascade_count; ++i) {
    auto pass = frame.render({
      .name = "Sun shadows",
      .depth = {.texture = impl.shadow_map, .layer = i},
      .uses = draws,
    });
    draw_list(pass, &SurfacePipelines::shadow, i + 1, i + 1);
  }

  for (u32 i = 0; i < light_views.size(); ++i) {
    auto view = sun_views + i;
    auto pass = frame.render({
      .name = "Light shadow",
      .depth = {.texture = impl.light_shadow_map, .layer = i},
      .uses = draws,
    });
    draw_list(pass, &SurfacePipelines::shadow, view, view);
  }

  if (!looks_around.empty() || !unsettled.empty()) {
    // Everything that a probe sees, in six pictures beside each other.
    TextureDesc desc{.format = light_format, .width = probe_side * probe_sides, .height = probe_side, .target = true};
    // Names this short need nothing from the heap.
    desc.name = "Probe light";
    auto around = frame.temporary(desc);
    desc.format = motion_format;
    desc.name = "Probe motion";
    auto around_motion = frame.temporary(desc);
    desc.format = depth_format;
    desc.target = false;
    desc.name = "Probe depth";
    auto around_depth = frame.temporary(desc);
    for (auto *made : {&around, &around_motion, &around_depth}) {
      if (!*made) {
        return fail(made->error());
      }
    }
    for (u32 i = 0; i < looks_around.size(); ++i) {
      auto &look = looks_around[i];
      auto &object = *probe_objects[look.box];
      auto first_list = first_probe_view + i * probe_lists;
      auto sun_list = first_list + probe_sides;
      auto &sides = fresh(scratch.probe_sides);
      Light middle{.position = look.position, .range = object.desc.reach};
      // Exactly a quarter of a turn, without the margin that shadows need.
      add_light_views(middle, 1u << 31, sides, probe_near);
      auto cascade = sun_cascade(look.position, object.desc.reach, sun, probe_shadow_size);
      auto seen = data;
      seen.camera = look.position;
      seen.shadow_map = device.sampled(impl.probe_shadow);
      seen.cascades.fill(cascade.matrix);
      seen.cascade_texels.fill(cascade.texel);
      seen.cascade_ends.fill(1e6f);
      seen.size = {static_cast<f32>(probe_side), static_cast<f32>(probe_side)};
      seen.output_size = seen.size;
      seen.near_distance = probe_near;
      seen.jitter = {};
      seen.mip_bias = 0;
      seen.fog_density = 0;
      seen.decal_count = 0;
      seen.transparent = false;
      seen.mirrors = false;
      seen.contact = 0;
      seen.probe_look = true;
      for (auto *none :
        {&seen.clusters,
          &seen.occlusion,
          &seen.last_light,
          &seen.bounced,
          &seen.ray_scene,
          &seen.clouds,
          &seen.detail,
          &seen.cloud_shadow,
          &seen.solid_light,
          &seen.solid_depth,
          &seen.fog_volume}) {
        *none = no_index;
      }
      auto &frames = fresh(scratch.probe_frames);
      auto &turns = fresh(scratch.probe_turns);
      auto &views = fresh(scratch.probe_views);
      for (auto &side : sides) {
        seen.view = side.view;
        seen.view_projection = side.view_projection;
        seen.last_view_projection = side.view_projection;
        seen.projection = side.projection;
        frames.push_back(frame.uniforms(seen));
        turns.push_back(side.view);
        views.push_back({.planes = side.planes});
      }
      views.push_back({.planes = cascade.planes});
      frames.push_back(frames[0]);
      for (auto &view : views) {
        view.level_scale = static_cast<f32>(probe_side) / 2 / impl.options.level_error;
        view.resting = true;
      }
      if (count) {
        auto pass = frame.compute({
          .name = "Cull for a probe",
          .uses =
            {
              {impl.arguments, Access::storage},
              {impl.counts, Access::storage},
              {impl.draw_counts, Access::storage},
            },
        });
        pass.bind(impl.pipelines.cull);
        for (u32 j = 0; j < probe_lists; ++j) {
          pass.uniforms(1, frames[j]);
          cull(pass, first_list + j, views[j]);
        }
      }
      if (group_count) {
        find_in_sets(
          first_list,
          views,
          [](u32) {
            return true;
          },
          false,
          frames);
      }
      // Both sides of everything, so that a probe within a wall sees that it is.
      auto draw_both = [&](RenderPass &pass, auto kind, u32 view, u32 list, u64 uniforms) {
        for (u32 j = 0; j < shaders.size(); ++j) {
          auto &kinds = shaders[j].*kind;
          auto solid_kind = kinds.size() > 2 ? 3 : 1;
          DrawPipelines chosen{kinds[solid_kind], kinds[1], kinds[1], kinds[solid_kind]};
          impl.draw_instances(pass, chosen, j, view, list, buckets(list), uniforms);
          if (group_count) {
            impl.draw_sets(pass, chosen, j, view, list, set_buckets, uniforms);
          }
        }
      };
      auto each_side = [&](RenderPass &pass, auto kind) {
        for (u32 j = 0; solid && j < probe_sides; ++j) {
          pass.viewport({
            .x = static_cast<f32>(j * probe_side),
            .width = static_cast<f32>(probe_side),
            .height = static_cast<f32>(probe_side),
          });
          pass.scissor(static_cast<i32>(j * probe_side), 0, probe_side, probe_side);
          draw_both(pass, kind, 0, first_list + j, frames[j]);
        }
      };
      if (shadows) {
        auto pass = frame.render({
          .name = "Sun shadows for a probe",
          .depth = {.texture = impl.probe_shadow},
          .uses = draws,
        });
        draw_both(pass, &SurfacePipelines::shadow, 1, sun_list, frames[0]);
      }
      {
        auto pass = frame.render({.name = "Depth for a probe", .depth = {.texture = *around_depth}, .uses = draws});
        each_side(pass, &SurfacePipelines::depth);
      }
      {
        auto uses = draws;
        uses.insert(uses.end(), sky_uses.begin(), sky_uses.end());
        uses.insert(uses.end(), probe_uses.begin(), probe_uses.end());
        if (shadows) {
          uses.emplace_back(impl.probe_shadow, Access::sampled);
        }
        if (!light_views.empty()) {
          uses.emplace_back(impl.light_shadow_map, Access::sampled);
        }
        auto pass = frame.render({
          .name = "Surfaces for a probe",
          .colors = {{.texture = *around}, {.texture = *around_motion}},
          .depth = {.texture = *around_depth, .load = Load::load, .read_only = true},
          .uses = std::move(uses),
        });
        each_side(pass, &SurfacePipelines::surface);
      }
      {
        Uses uses{
          {*around, Access::sampled},
          {*around_depth, Access::sampled},
          {object.wanted, Access::storage},
          {object.distances, Access::storage},
        };
        uses.insert(uses.end(), sky_uses.begin(), sky_uses.end());
        auto pass = frame.compute({.name = "Light of a probe", .uses = std::move(uses)});
        pass.uniforms(1, frames[0]);
        auto &half_size = object.gpu.half_size;
        auto &counts = object.gpu.counts;
        Vec3 apart{
          half_size.x / static_cast<f32>(counts[0]),
          half_size.y / static_cast<f32>(counts[1]),
          half_size.z / static_cast<f32>(counts[2])};
        ProbeConstants constants{
          .light = device.sampled(*around),
          .depth = device.sampled(*around_depth),
          .views = frame.structured(std::span<const Matrix>(turns)),
          .target = device.storage(object.wanted),
          .distances = device.storage(object.distances),
          .tile = {look.number % object.gpu.columns, look.number / object.gpu.columns},
          // Surfaces only ask probes of the cell that they are in.
          .farthest = std::min(4 * length(apart), object.desc.reach),
          .near_distance = probe_near,
        };
        if (pass.bind(impl.pipelines.probe)) {
          pass.constants(constants);
          pass.dispatch(1, 1);
        }
        if (pass.bind(impl.pipelines.probe_distance)) {
          pass.constants(constants);
          pass.dispatch(probe_distance_side / 8, probe_distance_side / 8);
        }
      }
    }
    for (auto *object : unsettled) {
      auto pass = frame.compute({
        .name = "Change of probes",
        .uses = {{object->wanted, Access::sampled}, {object->light, Access::storage}},
      });
      auto passed = std::max(scene.seconds, 0.0f);
      if (pass.bind(impl.pipelines.probe_follow)) {
        pass.constants(
          ProbeConstants{
            .light = device.sampled(object->wanted),
            .target = device.storage(object->light),
            .amount = 1 - std::exp(-3 * passed),
            .gain = 4 * passed,
          });
        auto size = device.description(object->light);
        pass.dispatch((size.width + 7) / 8, (size.height + 7) / 8);
      }
    }
    frame.release(*around);
    frame.release(*around_motion);
    frame.release(*around_depth);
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
    if (solid) {
      draw_list(pass, &SurfacePipelines::depth, 0, 0);
    }
  }
  if (solid) {
    // What was hidden in the last picture may have come into view since, so this looks again.
    impl.build_pyramid(frame, state, *depth);
    CullView again{
      .planes = camera.planes,
      .mode = 2,
      .hidden = device.sampled(impl.hidden),
      .pyramid_view = camera.view,
      .eye = {eye.x, eye.y, eye.z, 1},
      .pyramid_projection = camera.projection,
      .pyramid_near = scene.camera.near_distance,
      .has_pyramid = true,
    };
    Uses uses{
      {impl.arguments, Access::storage},
      {impl.counts, Access::storage},
      {impl.draw_counts, Access::storage},
      {state.pyramid, Access::sampled},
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
    if (group_count) {
      find_in_sets(
        last_view,
        {&again, 1},
        [](u32) {
          return true;
        },
        true);
    }
    auto pass = frame.render({
      .name = "Depth again",
      .depth = {.texture = *depth, .load = Load::load},
      .uses = draws,
    });
    draw_list(pass, &SurfacePipelines::depth, 0, last_view);
  }
  /// What everything between the camera and a surface needs to know.
  auto air_uses = sky_uses;
  if (hazy) {
    auto uses = sky_uses;
    uses.emplace_back(*depth, Access::sampled);
    if (shadows) {
      uses.emplace_back(impl.shadow_map, Access::sampled);
    }
    if (!light_views.empty()) {
      uses.emplace_back(impl.light_shadow_map, Access::sampled);
    }
    if (!lights.empty() || !decals.empty()) {
      uses.emplace_back(impl.clusters, Access::sampled);
    }
    impl.light_fog(frame, state, scene, continues, std::move(uses), frame_data);
    air_uses.emplace_back(impl.fog_volume, Access::sampled);
  }
  CloudConstants cloud_cover;
  if (cloudy) {
    cloud_cover = impl.draw_clouds(
      frame,
      state,
      scene,
      *depth,
      continues,
      air_uses,
      cloud_center,
      cloud_volume,
      frame_data);
  }
  if (traces) {
    impl.bounce(frame, state, *depth, rooms, looks_back ? past : Texture{}, continues, ray_uses, frame_data);
  }
  if (*occlusion) {
    TextureDesc desc{
      .format = Format::r32_float,
      .width = std::max(width / 2, 1u),
      .height = std::max(height / 2, 1u),
      .mips = std::min(5u, static_cast<u32>(std::bit_width(std::min(width, height) | 2)) - 1),
      .storage = true,
      .name = "Picked depth",
    };
    auto picked = frame.temporary(desc);
    if (!picked) {
      return fail(picked.error());
    }
    {
      auto pass = frame.compute({.name = "Pick", .uses = {{*depth, Access::sampled}, {*picked, Access::storage}}});
      pass.bind(impl.pipelines.pick);
      for (u32 i = 0; i < desc.mips; ++i) {
        pass.constants(
          EffectConstants{.source = device.sampled(*depth), .target = device.storage(*picked, i), .flag = i + 1});
        pass.dispatch((std::max(desc.width >> i, 1u) + 7) / 8, (std::max(desc.height >> i, 1u) + 7) / 8);
      }
    }
    impl.effect(
      frame,
      "Occlusion",
      impl.pipelines.occlusion,
      {{*depth, Access::sampled}, {*picked, Access::sampled}, {*rough_occlusion, Access::storage}},
      {
        .source = device.sampled(*picked),
        .target = device.storage(*rough_occlusion),
        .depth = device.sampled(*depth),
        .flag = desc.mips,
        .size = target_size,
      },
      frame_data);
    frame.release(*picked);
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
  auto record = [&](Stage stage, const StageInput &input) {
    for (auto &pass : scene.passes) {
      if (pass.stage == stage && pass.record) {
        pass.record(pass.context, frame, input);
      }
    }
  };
  StageInput stage_input{
    .light = *light,
    .motion = *motion,
    .depth = *depth,
    .width = width,
    .height = height,
    .frame_data = frame_data,
  };
  {
    Uses uses;
    if (*occlusion) {
      uses.emplace_back(*occlusion, Access::sampled);
    }
    if (shadows) {
      uses.emplace_back(impl.shadow_map, Access::sampled);
    }
    if (cloudy) {
      uses.emplace_back(state.clouds[state.step % 2], Access::sampled);
      uses.emplace_back(state.cloud_guides[state.step % 2], Access::sampled);
    }
    if (cloud_volume) {
      uses.emplace_back(impl.cloud_volume, Access::sampled);
    }
    bool reads_depth = !particles.empty() || !emitters.empty() || reflects || cloudy || skin || data.contact > 0 ||
      !scene.passes.empty();
    if (reads_depth) {
      uses.emplace_back(*depth, Access::sampled);
    }
    ray_mirrors = ray_mirrors && uses_rays;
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
      uses.emplace_back(state.guides[1 - state.step % 2], Access::sampled);
    }
    if (traces) {
      uses.emplace_back(rooms[1], Access::sampled);
      uses.emplace_back(state.guides[state.step % 2], Access::sampled);
    }
    uses.insert(uses.end(), air_uses.begin(), air_uses.end());
    uses.insert(uses.end(), probe_uses.begin(), probe_uses.end());
    if (!light_views.empty()) {
      uses.emplace_back(impl.light_shadow_map, Access::sampled);
    }
    if (!lights.empty() || !decals.empty()) {
      uses.emplace_back(impl.clusters, Access::sampled);
    }
    if (measures) {
      uses.emplace_back(impl.detail_buffer, Access::storage);
    }
    auto begin = [&](const char *name, Load load, List<ColorTarget, 8> more = {}) {
      List<ColorTarget, 8> colors{{.texture = *light, .load = load}, {.texture = *motion, .load = load}};
      colors.insert(colors.end(), more.begin(), more.end());
      auto everything = uses;
      everything.insert(everything.end(), draws.begin(), draws.end());
      auto pass = frame.render({
        .name = name,
        .colors = std::move(colors),
        .depth = {.texture = *depth, .load = Load::load, .read_only = true},
        .uses = std::move(everything),
      });
      pass.uniforms(1, frame_data);
      return pass;
    };
    /// From a surface shader on.
    auto draw_solid = [&](RenderPass &pass, u32 first_shader) {
      for (auto list : {0u, last_view}) {
        for (u32 i = first_shader; i < shaders.size(); ++i) {
          draw_with(pass, both_sides(shaders[i].surface), i, 0, list);
        }
      }
    };
    // The sky covers every pixel that no surface does.
    auto pass = begin("Surfaces", Load::discard);
    if (pass.bind(own_sky ? own_sky->picture : impl.pipelines.sky)) {
      pass.draw(3);
    }
    if (passes_at(Stage::before_surfaces)) {
      pass.end();
      stage_input.uses = uses;
      record(Stage::before_surfaces, stage_input);
      pass = begin("Surfaces", Load::load);
    }
    if (skin) {
      // Light that gets into skin goes to pictures of its own first.
      pass.end();
      pass = begin("Surfaces with skin", Load::load, {{.texture = *inside}, {.texture = *skins}});
      for (auto list : {0u, last_view}) {
        auto &pair = ray_mirrors ? impl.pipelines.traced_skin : impl.pipelines.surface_skin;
        draw_with(pass, both_sides(pair), 0, 0, list);
      }
      pass.end();
      uses.emplace_back(*inside, Access::sampled);
      uses.emplace_back(*skins, Access::sampled);
      pass = begin("Skin and blended surfaces", Load::load);
      draw_solid(pass, 1);
      if (pass.bind(impl.pipelines.scatter)) {
        pass.constants(std::array<u32, 2>{device.sampled(*inside), device.sampled(*skins)});
        pass.draw(3);
      }
    } else if (solid) {
      draw_solid(pass, 0);
    }
    if (cloudy && pass.bind(impl.pipelines.cloud_cover)) {
      pass.constants(cloud_cover);
      pass.draw(3);
    }
    if (copies) {
      pass.end();
      {
        auto copy = frame.copy({
          .name = "Copy solid things",
          .uses =
            {
              {*light, Access::copy_source},
              {*depth, Access::copy_source},
              {*solid_light, Access::copy_destination},
              {*solid_depth, Access::copy_destination},
            },
        });
        copy.copy(*light, {}, *solid_light, {});
        copy.copy(*depth, {}, *solid_depth, {});
      }
      uses.emplace_back(*solid_light, Access::sampled);
      uses.emplace_back(*solid_depth, Access::sampled);
      if (passes_at(Stage::after_surfaces)) {
        auto input = stage_input;
        input.solid_light = *solid_light;
        input.solid_depth = *solid_depth;
        input.uses = uses;
        record(Stage::after_surfaces, input);
      }
      pass = begin("Blended surfaces", Load::load);
    }
    pass.constants(0u);
    pass.indices(impl.indices);
    pass.vertices(0, impl.numbers, sizeof(Which));
    for (u32 i = count; i < instances.size(); ++i) {
      auto &mesh = meshes[instances[i].mesh];
      auto &material = materials[instances[i].material];
      if (pass.bind(shaders[material.bucket / draw_kinds].blended[(material.flags & two_sided_flag) != 0])) {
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
    finished = state.history[(state.step + 1) % 2];
    Uses uses{
      {*light, Access::sampled},
      {*motion, Access::sampled},
      {*depth, Access::sampled},
      {finished, Access::storage},
    };
    if (auto &upscaler = impl.options.upscaler; upscaler && !view_handle) {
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
      auto past_moves = state.moves[state.step % 2];
      auto next_moves = state.moves[(state.step + 1) % 2];
      uses.emplace_back(next_moves, Access::storage);
      if (continues) {
        uses.emplace_back(past, Access::sampled);
        uses.emplace_back(past_moves, Access::sampled);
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
          .past_moves = device.sampled(past_moves),
          .next_moves = device.storage(next_moves),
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
      {{impl.histogram, Access::storage}, {state.exposure, Access::storage}},
      {
        .source = device.storage(impl.histogram),
        .target = device.storage(state.exposure),
        .flag = continues,
        .size = {1, 1},
        .amount = 1 - std::exp(-std::max(scene.seconds, 0.0f) * 3),
      },
      frame_data);
  }
  Result<Texture> bloom = Texture{};
  if (impl.options.bloom > 0) {
    bloom = impl.bloom(frame, state, finished, frame_data);
    if (!bloom) {
      return fail(bloom.error());
    }
  }
  {
    Uses uses{{finished, Access::sampled}};
    if (*bloom) {
      uses.emplace_back(*bloom, Access::sampled);
    }
    if (impl.options.automatic_exposure) {
      uses.emplace_back(state.exposure, Access::sampled);
    }
    auto pass = frame.render({
      .name = "Tone map",
      .colors = {{.texture = target, .load = Load::discard}},
      .uses = uses,
    });
    pass.uniforms(1, frame_data);
    auto &grading = scene.grading;
    pass.constants(
      ToneConstants{
        .source = device.sampled(finished),
        .bloom = *bloom ? device.sampled(*bloom) : no_index,
        .table = grading.table ? device.sampled(grading.table) : no_index,
        .next_table = grading.next_table ? device.sampled(grading.next_table) : no_index,
        .tint = grading.tint,
        .contrast = grading.contrast,
        .saturation = grading.saturation,
        .next = std::clamp(grading.next, 0.0f, 1.0f),
      });
    if (pass.bind(impl.pipelines.tone_map)) {
      pass.draw(3);
    }
  }
  record(
    Stage::after_tone_mapping,
    {
      .target = target,
      .width = description.width,
      .height = description.height,
      .frame_data = frame_data,
    });
  if (auto &generator = impl.options.frame_generator; generator && !view_handle) {
    Uses uses{{*depth, Access::sampled}, {*motion, Access::sampled}};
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
  for (auto texture :
    {*bloom, *occlusion, *rough_occlusion, *motion, *inside, *skins, *solid_light, *solid_depth, rooms[0], rooms[1]}) {
    if (texture) {
      frame.release(texture);
    }
  }
  frame.release(*light);
  frame.release(*depth);
  if (solid) {
    auto readback = frame.read_back(impl.counts);
    std::scoped_lock lock(impl.mutex);
    impl.counted.push_back({readback, count, last_view, view_handle});
  }
  if (measures) {
    auto readback = frame.read_back(impl.detail_buffer);
    std::scoped_lock lock(impl.mutex);
    impl.measured.push_back(readback);
  }
  state.last_camera = camera;
  state.last_near = scene.camera.near_distance;
  state.last_position = scene.camera.position;
  return {};
}

} // namespace dazzle
