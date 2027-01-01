#pragma once

#include <dazzle/gpu/frame.hpp>
#include <dazzle/gpu/pipeline.hpp>
#include <dazzle/workers.hpp>

namespace dazzle {

struct DeviceOptions {
  /// Part of the name of the graphics card to use. Empty takes the fastest.
  std::string adapter;
  /// Render on the processor with WARP. Slow, but exact and always there.
  bool software = false;
  /// Check every call and log mistakes. Costs a lot of time; for development only.
  bool validation = false;
  /// Also check on the GPU what shaders do. Much slower still.
  bool gpu_validation = false;
  /// Frames that the CPU may prepare ahead. Three can raise the frame rate; two keep the delay short.
  u32 frames_in_flight = 2;
  /// Compile pipelines on these threads instead of in the call that makes them.
  Workers workers;
  /// A file that remembers compiled pipelines between runs. Empty keeps nothing.
  std::string pipeline_cache;
};

/// What the graphics card can do beyond what Dazzle always needs.
struct Capabilities {
  std::string adapter;
  u32 vendor = 0;
  u32 device = 0;
  u64 video_memory = 0;
  /// Shares its memory with the processor.
  bool integrated = false;
  bool software = false;
  /// 0x66 for Shader Model 6.6.
  u32 shader_model = 0;
  bool mesh_shaders = false;
  bool ray_tracing = false;
  /// Rays in any shader and indirect ray dispatches.
  bool inline_ray_tracing = false;
  bool shading_rate = false;
  bool shading_rate_image = false;
  bool additional_shading_rates = false;
  /// Pixels along the side of a shading rate tile.
  u32 shading_rate_tile = 0;
  bool sparse_textures = false;
  bool sampler_feedback = false;
  bool work_graphs = false;
  /// Present without waiting for the display.
  bool tearing = false;
};

/// Video memory in bytes. Going over the budget makes everything slow.
struct MemoryInfo {
  u64 used = 0;
  u64 budget = 0;
};

/// Time that one pass took in the newest frame that the GPU has finished.
struct PassTiming {
  std::string name;
  /// Since the first pass of the frame began, in milliseconds.
  f64 start_ms = 0;
  f64 gpu_ms = 0;
  /// Time between creating the pass and ending it.
  f64 cpu_ms = 0;
  bool async = false;
};

/// A graphics card, and the owner of everything made from it. Methods may be called from any thread at once, except
/// that only one Frame exists at a time and that begin_frame() and submit() belong to the thread that uses it.
///
/// Destroying a handle is always safe: the object stays until the GPU has finished with it. Everything that is left
/// goes with the Device.
class Device {
public:
  static Result<Device> create(const DeviceOptions &options = {});
  /// Waits for the GPU first.
  ~Device();
  Device(Device &&) noexcept;
  Device &operator=(Device &&) noexcept;

  const Capabilities &capabilities() const noexcept;
  MemoryInfo memory() const;
  /// Bytes that one texture takes. Zero for sparse textures.
  u64 memory(Texture texture) const;

  Result<Texture> create_texture(const TextureDesc &desc);
  Result<Buffer> create_buffer(const BufferDesc &desc);
  void destroy(Texture texture);
  void destroy(Buffer buffer);
  void destroy(Pipeline pipeline);

  /// Fill something that no frame has used yet, in the background. Frames that use it later wait for it on the GPU, so
  /// there is nothing to wait for here. The data is copied before the call returns. Use a CopyPass to change what
  /// frames already use.
  Result<void> upload(
    Texture texture,
    std::span<const std::byte> data,
    const TextureRegion &region = {},
    u32 row_pitch = 0);
  Result<void> upload(Buffer buffer, std::span<const std::byte> data, u64 offset = 0);

  /// Make a buffer and fill it.
  template <class T>
  Result<Buffer> create_buffer(std::span<const T> elements, std::string name, bool structured = true)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    auto bytes = std::as_bytes(elements);
    auto buffer = create_buffer(
      BufferDesc{.size = bytes.size(), .stride = structured ? u32{sizeof(T)} : 0, .name = std::move(name)});
    if (buffer) {
      if (auto filled = upload(*buffer, bytes); !filled) {
        destroy(*buffer);
        return fail(filled.error());
      }
    }
    return buffer;
  }

  /// Tiles of a sparse texture.
  SparseLayout sparse_layout(Texture texture) const;
  /// Give tiles memory. Their content is undefined until upload(). Mapping a tile again changes nothing.
  Result<void> map_tiles(Texture texture, std::span<const TileRegion> regions);
  /// Take the memory back. Shaders read zero there from the next submitted frame on.
  void unmap_tiles(Texture texture, std::span<const TileRegion> regions);
  /// upload() waits for the memory of new tiles by itself. Anything else that writes to them outside of a frame, such
  /// as Storage, must wait until tiles_ready() is true for the value that tile_ticket() had after map_tiles().
  u64 tile_ticket() const;
  bool tiles_ready(u64 ticket) const;

  /// Make a texture in which shaders record what they wanted to sample from another, through storage() and
  /// FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP>. Each texel of the record covers a square region of this size, a power
  /// of two from 4 up to half of the texture. Needs Capabilities::sampler_feedback.
  Result<Texture> create_feedback(Texture texture, u32 region);

  /// Move something evictable out of video memory once the GPU has finished with it, or back in, which blocks. Frames
  /// must not use it in between. Every evict() needs one make_resident(). Residency does this by itself.
  void evict(Texture texture);
  void evict(Buffer buffer);
  Result<void> make_resident(Texture texture);
  Result<void> make_resident(Buffer buffer);

  /// Whether the data of every upload() so far has arrived.
  bool uploads_finished() const;

  const TextureDesc &description(Texture texture) const;
  const BufferDesc &description(Buffer buffer) const;
  /// Address of a buffer in Memory::upload or Memory::readback, which stays the same for its whole life.
  std::span<std::byte> mapped(Buffer buffer) const;
  u64 address(Buffer buffer) const;

  /// Index for ResourceDescriptorHeap in shaders. It stays the same until the object is destroyed, or until
  /// show_from().
  u32 sampled(Texture texture) const;
  u32 sampled(Buffer buffer) const;
  /// From now on sampled(texture) returns an index without the levels finer than this one, which need no content then.
  /// Shaders keep using whatever index they were given.
  void show_from(Texture texture, u32 mip);
  /// A part of a texture. Repeated calls return the same index.
  u32 sampled(Texture texture, const TextureRange &range);
  /// The stencil of a depth format.
  u32 sampled_stencil(Texture texture);
  /// Index for writing from shaders, one mip level at a time.
  u32 storage(Texture texture, u32 mip = 0) const;
  u32 storage(Buffer buffer) const;
  /// Index for SamplerDescriptorHeap. Equal descriptions share one. There is room for 2048.
  u32 sampler(const SamplerDesc &desc);

  /// Start making a pipeline. With workers this returns at once, and mistakes in the shaders show up in status() and
  /// the log. Without them it compiles before returning.
  Result<Pipeline> create_pipeline(const GraphicsPipelineDesc &desc);
  Result<Pipeline> create_pipeline(const ComputePipelineDesc &desc);
  /// Replace the shaders and settings behind a handle while the program runs. Keeps the old ones if the new ones fail.
  Result<void> reload(Pipeline pipeline, const GraphicsPipelineDesc &desc);
  Result<void> reload(Pipeline pipeline, const ComputePipelineDesc &desc);
  PipelineStatus status(Pipeline pipeline) const;
  /// Block until it is ready or has failed.
  PipelineStatus wait(Pipeline pipeline) const;
  /// Pipelines that are still being compiled, for a loading screen.
  u32 pipelines_compiling() const noexcept;
  /// Write the pipeline cache now instead of when the Device is destroyed.
  Result<void> save_pipeline_cache();

  /// Reserve memory for rays. Nothing can be hit before Frame::build().
  Result<RayMesh> create_ray_mesh(const RayMeshDesc &desc);
  Result<RayScene> create_ray_scene(u32 instance_limit, std::string name = {});
  /// Compiles before it returns, so call it from a worker if that takes too long.
  Result<RayPipeline> create_ray_pipeline(const RayPipelineDesc &desc);
  Result<WorkGraph> create_work_graph(const WorkGraphDesc &desc);
  void destroy(WorkGraph graph);
  /// Bytes of video memory that it takes now.
  u64 memory(RayMesh mesh) const;
  void destroy(RayMesh mesh);
  void destroy(RayScene scene);
  void destroy(RayPipeline pipeline);
  /// Index of a RaytracingAccelerationStructure in ResourceDescriptorHeap.
  u32 sampled(RayScene scene) const;
  /// Stands for the scene in the uses of a pass, together with Access::rays.
  Buffer buffer(RayScene scene) const;

  /// Start a frame. Waits while the GPU is too far behind.
  Result<Frame> begin_frame();
  /// Hand a frame to the GPU and present what it acquired. Every pass must have ended.
  Result<void> submit(Frame frame);
  /// Wait until the GPU has nothing left to do.
  Result<void> wait_idle();

  /// Data of a finished readback, once. Empty while the GPU still works on it.
  std::optional<std::vector<std::byte>> read(Readback readback);
  /// The same into a list that is used again and again, so that nothing asks the heap. False while the GPU works on it.
  bool read(Readback readback, std::vector<std::byte> &out);

  /// Timings of the newest finished frame, in order.
  std::vector<PassTiming> timings() const;
  /// Mistakes that validation has found so far.
  u32 validation_errors() const noexcept;
  /// The card was removed or stopped responding. Destroy this Device and everything that uses it, and only then create
  /// a new one: until it is gone, create() returns Errc::device_lost for the same card.
  bool lost() const noexcept;

  /// The ID3D12Device and the graphics ID3D12CommandQueue, for libraries that need them.
  void *native_device() const noexcept;
  void *native_queue() const noexcept;
  /// The ID3D12Resource of an object.
  void *native_resource(Texture texture) const noexcept;
  void *native_resource(Buffer buffer) const noexcept;

  /// Internal.
  detail::DeviceState &state() const noexcept
  {
    return *state_;
  }

private:
  explicit Device(std::unique_ptr<detail::DeviceState> state) noexcept;

  std::unique_ptr<detail::DeviceState> state_;
};

} // namespace dazzle
