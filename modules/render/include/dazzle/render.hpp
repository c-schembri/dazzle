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
  /// Smooth edges by blending each picture with earlier ones.
  bool antialiasing = true;
  /// Does that instead, if there is one. Ignored without antialiasing.
  Upscaler upscaler;
  FrameGenerator frame_generator;
  /// Darken corners and creases that little light of the sky gets into.
  bool ambient_occlusion = true;
  /// Mirror what the last picture showed in smooth surfaces. Things outside of it are missing, and give way to the sky.
  /// Needs antialiasing.
  bool screen_reflections = true;
  /// Follow light from surface to surface with rays, so that lit walls light a room and closed rooms are dark. Takes
  /// the place of ambient occlusion. Blended surfaces do not take part. Each instance with joints or morph weights
  /// costs more, because rays need to learn its shape anew for every picture. Does nothing without
  /// Capabilities::inline_ray_tracing.
  bool ray_traced_light = false;
  /// Follow rays to what smooth surfaces mirror, where the last picture does not show it. Leaves out blended surfaces,
  /// and shows metal as if it were painted. Does nothing without Capabilities::inline_ray_tracing.
  bool ray_traced_reflections = false;
  /// Find out how large the textures of each material need to be, for texels().
  bool measure_detail = false;
  /// Part of the light that spreads around bright places. Zero turns it off.
  f32 bloom = 0.04f;
  /// Adapt to how bright the scene is, like an eye.
  bool automatic_exposure = false;
};

/// What the newest finished frame drew.
struct RenderStats {
  /// Solid and cutout instances in the scene.
  u32 instances = 0;
  /// Those that the GPU found in view of the camera, and not hidden behind others.
  u32 visible = 0;
  /// Instances drawn into all shadow maps together.
  u32 shadow_draws = 0;
  /// Triangles drawn for the camera.
  u32 triangles = 0;
};

/// Draws scenes of physically based materials. The GPU picks the instances and levels of detail to draw.
///
/// Meshes, materials and environments may be made and destroyed on any thread. draw() belongs to the thread that made
/// the Frame. The Device must stay where it is and outlive the Renderer, and textures must outlive the materials that
/// name them.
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
  void destroy(Mesh mesh);
  void destroy(Material material);
  void destroy(Environment environment);

  /// Draw a scene over a whole texture, which must have been created with target. Call it once for each frame, with
  /// targets of the same size: what it remembers of the last picture starts anew when the size changes.
  Result<void> draw(Frame &frame, const Scene &scene, Texture target);

  RenderStats stats();
  /// How many texels across a texture of this material the newest pictures could show, as TextureStreamer::want() takes
  /// it. Zero if it was not in any of them, or without RendererOptions::measure_detail.
  f32 texels(Material material);
  /// Bytes of video memory that a mesh takes.
  u64 memory(Mesh mesh) const;

private:
  struct Impl;

  explicit Renderer(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
