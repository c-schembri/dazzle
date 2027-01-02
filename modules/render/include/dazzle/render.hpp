#pragma once

#include <dazzle/gpu/device.hpp>
#include <dazzle/gpu/swapchain.hpp>
#include <dazzle/render/resolution.hpp>
#include <dazzle/render/scene.hpp>

namespace dazzle {

/// What an Upscaler makes a finished picture from.
struct UpscaleInput {
  /// Linear light in rgba16_float, before exposure and tone mapping.
  Texture light;
  /// Runs from 1 at the near distance to 0 infinitely far away.
  Texture depth;
  /// How far each place moved since the last picture, as a part of the width and height, to the right and down.
  /// Subtract it to find where the place was. Leaves out the jitter.
  Texture motion;
  /// Write linear light to this one, in rgba16_float. It keeps its content for one more picture.
  Texture output;
  u32 width = 0;
  u32 height = 0;
  u32 output_width = 0;
  u32 output_height = 0;
  /// How far the samples of this picture moved everything, in drawn pixels, to the right and down.
  Vec2 jitter;
  /// What the light will be multiplied by before tone mapping, or zero if the GPU finds that out later.
  f32 exposure = 1;
  f32 near_distance = 0;
  /// From the lower to the upper edge, in radians.
  f32 field_of_view = 0;
  f32 seconds = 0;
  /// This picture has nothing to do with the last one.
  bool reset = false;
};

/// Takes the place of the antialiasing and scaling of Dazzle, for libraries such as DLSS, FSR and XeSS.
struct Upscaler {
  /// Called in every draw() with a pass that may read the inputs and write the output. Libraries record into
  /// Pass::native_list() with Device::native_resource(), and need not put back any state.
  void (*record)(void *context, ComputePass &pass, const UpscaleInput &input) = nullptr;
  void *context = nullptr;

  explicit operator bool() const noexcept
  {
    return record;
  }
};

/// What a FrameGenerator needs to know about a picture. The members mean the same as in UpscaleInput.
struct FrameInput {
  Texture depth;
  Texture motion;
  u32 width = 0;
  u32 height = 0;
  u32 output_width = 0;
  u32 output_height = 0;
  Vec2 jitter;
  Vec3 position;
  Quat rotation;
  f32 near_distance = 0;
  f32 field_of_view = 0;
  f32 seconds = 0;
  bool reset = false;
};

/// Lets a library make more pictures in between two that were drawn. Such a library usually needs a PresentHook of the
/// Swapchain too, to show them.
struct FrameGenerator {
  /// Called at the end of every draw() with a pass that may read the inputs, as for an Upscaler.
  void (*record)(void *context, ComputePass &pass, const FrameInput &input) = nullptr;
  void *context = nullptr;

  explicit operator bool() const noexcept
  {
    return record;
  }
};

/// The functions of a program for surfaces, compiled for everything that the renderer does with them. They come from
/// one HLSL file that includes <dazzle/render/surface.hlsli>.
struct SurfaceCode {
  /// Entry SurfaceVS.
  Shader vertex;
  /// Entry CutoutPS, for depth and shadows.
  Shader cutout;
  /// Entry SurfacePS.
  Shader pixel;
  /// Entry SurfacePS with TRACED=1. Only RendererOptions::ray_traced_reflections needs it. Without it the surface
  /// mirrors as if there were no rays.
  Shader traced;

  /// Read what dazzle_add_surface(<target> NAME <name> ...) made.
  static Result<SurfaceCode> load(std::string_view name);
};

struct SurfaceShaderDesc {
  SurfaceCode code;
  /// Metres that the vertex function moves vertices at most. If this is too small, things vanish at the edge of the
  /// picture.
  f32 reach = 0;
  std::string name = "Surface of the program";
};

/// The function of a program for the sky, compiled from an HLSL file that includes <dazzle/render/sky.hlsli>.
struct SkyCode {
  /// Entry SkyPS.
  Shader picture;
  /// Entry SkyCS.
  Shader cube;

  /// Read what dazzle_add_sky(<target> NAME <name> ...) made.
  static Result<SkyCode> load(std::string_view name);
};

struct SkyShaderDesc {
  SkyCode code;
  /// Texels along each side of the cube that lights surfaces and shows up in mirrors, rounded up to a power of two.
  /// Every picture makes it anew, always with the same work, so the sky may change all the time.
  u32 size = 64;
  std::string name = "Sky of the program";
};

/// Where the finest level of a mesh lies on the GPU, for passes of the program that draw it in a way of their own.
struct MeshPlace {
  /// A StructuredBuffer of dazzle::Vertex, and indices of four bytes that count from the first vertex of the mesh.
  Buffer vertices;
  Buffer indices;
  /// A ByteAddressBuffer with MeshDesc::extra.
  Buffer extra;
  /// Or no_place for a mesh without vertices.
  u32 first_vertex = 0;
  u32 first_index = 0;
  u32 index_count = 0;
  /// In bytes, and those of each vertex.
  u32 first_extra = 0;
  u32 extra_stride = 0;
};

struct ViewDesc {
  /// Show no sky and no clouds behind things. Alpha then says how much of each pixel they cover, and colours are not
  /// multiplied by it, as Blend::alpha wants them. Needs a target with alpha.
  bool transparent = false;
};

struct RendererOptions {
  /// Of the texture that draw() draws into.
  Format target = Format::rgba8_srgb;
  /// What the values in that texture mean. Use those of the Swapchain.
  ColorSpace color_space = ColorSpace::srgb;
  /// For HDR: how bright white paper should look, and the brightest that the display can show.
  f32 paper_nits = 200;
  f32 maximum_nits = 1000;
  /// Room for all meshes together.
  u32 vertex_limit = 1 << 20;
  u32 index_limit = 1 << 22;
  /// Room for the vertices of meshes with a skeleton, and for those of all morph targets.
  u32 skin_limit = 1 << 18;
  u32 morph_limit = 1 << 18;
  /// Bytes for MeshDesc::extra of all meshes.
  u32 extra_limit = 1 << 22;
  /// Texels along the side of each of the four shadow maps of the sun.
  u32 shadow_size = 2048;
  /// Shadow maps for all other lights together, and the texels along their sides.
  u32 light_shadows = 24;
  u32 light_shadow_size = 512;
  /// A coarser level of a mesh is used when it strays by fewer pixels than this.
  f32 level_error = 0.5f;
  /// Leave out parts of meshes that are out of view, face away or are hidden, and not only whole instances. Meshes that
  /// move with joints or morph targets are still drawn whole.
  bool meshlets = true;
  /// Meshlets, each with up to 124 triangles, that one view or shadow map looks at. Instances beyond that are drawn
  /// whole. Memory for this grows with the scene.
  u32 meshlet_limit = 1 << 21;
  /// Parts of things in instance sets that one view or shadow map shows. Those beyond that are missing, and RenderStats
  /// counts them. Memory for this grows with the sets.
  u32 set_limit = 1 << 18;
  /// Smooth edges by blending each picture with earlier ones.
  bool antialiasing = true;
  /// Does that instead, if there is one. Ignored without antialiasing.
  Upscaler upscaler;
  FrameGenerator frame_generator;
  /// Darken corners and creases that little light of the sky gets into.
  bool ambient_occlusion = true;
  /// Let small things cast shadows of the sun right where they touch something, such as feet, stones and blades of
  /// grass. Shadow maps are too coarse for that. Looks at the picture alone, so things outside of it cast none.
  bool contact_shadows = false;
  /// Let things cast shadows into Scene::fog, which makes shafts of light, and let lamps glow in it. Without it haze is
  /// the same everywhere. Costs about the same for every picture, whatever its size.
  bool volumetric_fog = false;
  /// Mirror what the last picture showed in smooth surfaces. Things outside of it are missing, and give way to the sky.
  /// Needs antialiasing.
  bool screen_reflections = true;
  /// Follow light from surface to surface with rays, so that lit walls light a room and closed rooms are dark. Takes
  /// the place of ambient occlusion. Each instance with joints or morph weights costs more, because rays need to learn
  /// its shape anew for every picture. Does nothing without Capabilities::inline_ray_tracing.
  bool ray_traced_light = false;
  /// Follow rays to what smooth surfaces mirror, where the last picture does not show it. Leaves out particles, and
  /// shows metal, clear coats, cloth and skin as if they were painted. Does nothing without
  /// Capabilities::inline_ray_tracing.
  bool ray_traced_reflections = false;
  /// How many probes of Scene::probes look around in each picture, up to 16: first new ones near the camera, and then
  /// those that did so longest ago. Each costs time in every picture. Zero leaves all as they are.
  u32 probe_rate = 1;
  /// Find out how large the textures of each material need to be, for texels().
  bool measure_detail = false;
  /// Part of the light that spreads around bright places. Zero turns it off.
  f32 bloom = 0.04f;
  /// Adapt to how bright the scene is, like an eye.
  bool automatic_exposure = false;
  /// Turn light into colours that a display can show. Without this draw() leaves linear light, multiplied by the
  /// exposure, for a program that has its own way. Use a target with floats then, as Format::rgba16_float.
  bool tone_mapping = true;
};

/// What the newest finished frame drew.
struct RenderStats {
  /// Solid and cutout instances in the scene, without those in sets.
  u32 instances = 0;
  /// What the GPU found in view of the camera, and not hidden behind others: instances, and parts of things in sets.
  u32 visible = 0;
  /// Instances drawn into all shadow maps together.
  u32 shadow_draws = 0;
  /// Triangles drawn for the camera.
  u32 triangles = 0;
  /// Parts of things in sets that found no room in some view, because of RendererOptions::set_limit.
  u32 lost = 0;
};

/// Draws scenes of physically based materials. The GPU picks the instances and levels of detail to draw.
///
/// Meshes, materials, models, instance sets, light probes, shaders, views and environments may be made and destroyed on
/// any thread. draw() belongs to the thread that made the Frame. The Device must stay where it is and outlive the
/// Renderer, and textures must outlive the materials that name them.
class Renderer {
public:
  static Result<Renderer> create(Device &device, const RendererOptions &options = {});
  ~Renderer();
  Renderer(Renderer &&) noexcept;
  Renderer &operator=(Renderer &&) noexcept;

  /// Copies the triangles to the GPU in the background. Fails with Errc::out_of_memory when the limits are reached.
  Result<Mesh> create_mesh(const MeshDesc &desc);
  Result<Material> create_material(const MaterialDesc &desc);
  /// Change a material from the next draw() on. Textures of a TextureStreamer need none of this when more of them
  /// arrives.
  void update(Material material, const MaterialDesc &desc);
  /// Copies the picture, and prepares it in the first draw() that uses it. May be called on any thread.
  Result<Environment> create_environment(const EnvironmentDesc &desc);
  /// Take functions of the program for the surfaces of materials. With DeviceOptions::workers this returns before they
  /// are ready, and until then those materials look as if they had none.
  Result<SurfaceShader> create_surface_shader(const SurfaceShaderDesc &desc);
  /// Use others from the first draw() on that finds all of them ready. If one of them fails, the old ones stay, and the
  /// log says why.
  Result<void> reload(SurfaceShader shader, const SurfaceShaderDesc &desc);
  /// Of the newest functions that the shader was given. They count as compiling until a draw() has taken them over.
  PipelineStatus status(SurfaceShader shader);
  /// Materials that use it must go first.
  void destroy(SurfaceShader shader);
  Result<SkyShader> create_sky_shader(const SkyShaderDesc &desc);
  /// Use another function once it is ready. If it fails, the old one stays. The size stays as it was.
  Result<void> reload(SkyShader shader, const SkyShaderDesc &desc);
  void destroy(SkyShader shader);
  /// Takes up to 2 KB of memory for each of them. They know nothing until draw() has shown them for a while. Fails with
  /// Errc::invalid_argument without any, with more than 4096 or for a flat box.
  Result<LightProbes> create_light_probes(const LightProbesDesc &desc);
  /// The part of them that looked around at least once, from 0 to 1. Light that bounces more often takes longer.
  f32 filled(LightProbes probes);
  void destroy(LightProbes probes);
  /// Fails with Errc::invalid_argument without parts. Its meshes and materials must outlive it.
  Result<Model> create_model(const ModelDesc &desc);
  Result<InstanceSet> create_instance_set(const InstanceSetDesc &desc);
  /// Change or add things from some place on, in the next draw() that shows the set. They jump to their new place, so
  /// this is not for things that move all the time. Not for a set with a buffer of the program.
  void update(InstanceSet set, u32 first, std::span<const SetInstance> instances);
  /// Show only so many of them from now on, up to the capacity. Those that were never given are undefined.
  void resize(InstanceSet set, u32 count);
  void destroy(Model model);
  void destroy(InstanceSet set);
  void destroy(Mesh mesh);
  /// The room of a destroyed mesh is free again a few pictures later. This waits for the GPU and frees it at once, to
  /// replace so many meshes that the old and the new ones do not fit together. Call it between frames.
  Result<void> reclaim();
  void destroy(Material material);
  void destroy(Environment environment);

  /// Other options from the next draw() on, such as the size of shadow maps, ambient occlusion, reflections and rays.
  /// Everything made so far stays as it is. New shaders compile in the background with DeviceOptions::workers, and
  /// until they are ready pictures look as before. Fails with Errc::invalid_argument, and changes nothing, if the
  /// target, a limit for meshes or the use of meshlets differs. Belongs to the thread that calls draw().
  Result<void> change(const RendererOptions &options);
  const RendererOptions &options() const noexcept;

  /// For one more picture in each frame, such as a mirror, a map or a portrait.
  Result<View> create_view(const ViewDesc &desc = {});
  void destroy(View view);

  /// Draw a scene over a whole texture, which must have been created with target. Each view may be drawn once for each
  /// frame, and so may one picture without a view. What a view remembers of its last picture starts anew when the size
  /// of the target changes. Only the picture without a view uses an Upscaler and a FrameGenerator.
  Result<void> draw(Frame &frame, const Scene &scene, Texture target, View view = {});

  RenderStats stats(View view = {});
  /// How many texels across a texture of this material the newest pictures could show, as TextureStreamer::want() takes
  /// it. Zero if it was not in any of them, or without RendererOptions::measure_detail.
  f32 texels(Material material);
  /// Bytes of video memory that a mesh takes.
  u64 memory(Mesh mesh) const;
  /// Where a mesh lies on the GPU, until it is destroyed. Name the buffers in the uses of the pass: the vertices and the
  /// extra data as Access::sampled, and the indices as Access::indices. Joints and morph targets are left out.
  MeshPlace place(Mesh mesh) const;

private:
  struct Impl;

  explicit Renderer(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
