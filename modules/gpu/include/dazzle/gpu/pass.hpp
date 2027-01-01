#pragma once

#include <dazzle/gpu/rays.hpp>
#include <dazzle/gpu/resource.hpp>
#include <dazzle/gpu/streaming.hpp>
#include <string_view>
#include <type_traits>

namespace dazzle {

namespace detail {

struct PassState;

} // namespace detail

enum class Load : u8 {
  /// Keep what is there.
  load,
  clear,
  /// Whatever is there is no longer needed, and every pixel that matters will be written.
  discard,
};

struct ColorTarget {
  Texture texture;
  Load load = Load::clear;
  std::array<f32, 4> clear{};
  u32 mip = 0;
  u32 layer = 0;
  /// Average the samples into this texture when the pass ends.
  Texture resolve;
};

struct DepthTarget {
  Texture texture;
  Load load = Load::clear;
  f32 clear = 0;
  u8 clear_stencil = 0;
  u32 mip = 0;
  u32 layer = 0;
  /// Only test against it, so shaders may sample it at the same time.
  bool read_only = false;
};

struct RenderPassDesc {
  /// Read when the pass is made, as all of this.
  std::string_view name;
  List<ColorTarget, 8> colors;
  DepthTarget depth;
  Uses uses;
  /// Width and height if there is no target at all.
  u32 width = 0;
  u32 height = 0;
};

struct PassDesc {
  std::string_view name;
  Uses uses;
  /// Run beside the graphics work on the compute queue. Only compute passes may ask for it.
  bool async = false;
};

/// Memory that lives until the GPU has finished the frame.
struct FrameMemory {
  std::span<std::byte> bytes;
  /// Where the GPU finds it: for uniforms(), vertices and indices.
  u64 address = 0;
};

/// What every kind of pass can do. One thread records a pass at a time, but different passes may be recorded by
/// different threads at once. They reach the GPU in the order in which the Frame made them. A pass ends when it is
/// destroyed, which must happen before Device::submit().
class Pass {
public:
  Pass(Pass &&other) noexcept;
  Pass &operator=(Pass &&other) noexcept;
  ~Pass();

  /// Finish recording early.
  void end();

  /// Up to 128 bytes for register(b0). They stay until they are set again, also when the pipeline changes.
  template <class T>
  void constants(const T &value)
  {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 128 && sizeof(T) % 4 == 0);
    set_constants(&value, sizeof(T));
  }

  /// Memory of Frame::allocate() for register(b1) or register(b2).
  void uniforms(u32 slot, u64 address);

  /// Copy a value into memory of this frame for register(b1) or register(b2).
  template <class T>
  void uniforms(u32 slot, const T &value)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    uniforms(slot, copy_to_frame(&value, sizeof(T)));
  }

  /// Name a group of commands for debuggers.
  void begin_label(std::string_view name);
  void end_label();

  /// The ID3D12GraphicsCommandList, for what Dazzle does not cover. Put back any state you change.
  void *native_list() const noexcept;

protected:
  explicit Pass(detail::PassState *state) noexcept : state_(state)
  {
  }

  void set_constants(const void *data, u32 size);
  u64 copy_to_frame(const void *data, std::size_t size);

  detail::PassState *state_ = nullptr;
  friend class Frame;
};

struct Viewport {
  f32 x = 0;
  f32 y = 0;
  f32 width = 0;
  f32 height = 0;
  f32 near_depth = 0;
  f32 far_depth = 1;
};

enum class ShadingRate : u8 {
  full = 0x0,
  one_by_two = 0x1,
  two_by_one = 0x4,
  two_by_two = 0x5,
  /// These three need Capabilities::additional_shading_rates.
  two_by_four = 0x6,
  four_by_two = 0x9,
  four_by_four = 0xa,
};

/// Draws into its targets. The viewport and scissor start out covering all of them.
class RenderPass : public Pass {
public:
  /// Use a pipeline. Returns false, and skips draws until the next successful bind, if it failed to compile. Waits
  /// for one that is still compiling; check Device::status() first to draw something else meanwhile.
  bool bind(Pipeline pipeline);
  void viewport(const Viewport &viewport);
  void scissor(i32 x, i32 y, u32 width, u32 height);
  void stencil_reference(u8 value);
  void vertices(u32 slot, Buffer buffer, u32 stride, u64 offset = 0);
  void vertices(u32 slot, FrameMemory memory, u32 stride);
  /// Indices of two or four bytes.
  void indices(Buffer buffer, u32 index_size = 4, u64 offset = 0);
  void indices(FrameMemory memory, u32 index_size = 4);
  /// What draw_constant in bindings.hlsli holds, for finding the data of a draw. Indirect draws bring their own, and
  /// leave it undefined.
  void draw_constant(u32 value);
  void draw(u32 vertices, u32 instances = 1, u32 first_vertex = 0, u32 first_instance = 0);
  void draw_indexed(u32 indices, u32 instances = 1, u32 first_index = 0, i32 vertex_offset = 0, u32 first_instance = 0);
  /// Run mesh shaders, or amplification shaders if the pipeline has one.
  void draw_mesh(u32 x, u32 y = 1, u32 z = 1);
  /// Draw with arguments that the GPU wrote: DrawArguments, DrawIndexedArguments or MeshArguments. The count comes
  /// from another buffer if there is one, up to the limit.
  void draw_indirect(Buffer arguments, u64 offset, u32 limit, Buffer count = {}, u64 count_offset = 0);
  void draw_indexed_indirect(Buffer arguments, u64 offset, u32 limit, Buffer count = {}, u64 count_offset = 0);
  void draw_mesh_indirect(Buffer arguments, u64 offset, u32 limit, Buffer count = {}, u64 count_offset = 0);
  /// Like draw_indexed_indirect(), but with BatchedArguments. Much faster for many small draws, because nothing but the
  /// triangles changes between them. They find their data through an input with per_instance and first_instance.
  void draw_indexed_batched(Buffer arguments, u64 offset, u32 limit, Buffer count = {}, u64 count_offset = 0);
  /// Shade blocks of pixels at once. The coarser of this and the image counts.
  void shading_rate(ShadingRate rate);
  /// Rates for each tile of the screen, one ShadingRate in every r8_uint texel. Declare it with Access::shading_rate.
  void shading_rate_image(Texture image);

private:
  using Pass::Pass;
  friend class Frame;
};

/// Arguments for RenderPass::draw_indirect(). Each has a value of its own for draw_constant in
/// bindings.hlsli, which lets it find its data.
struct DrawArguments {
  u32 constant = 0;
  u32 vertices = 0;
  u32 instances = 1;
  u32 first_vertex = 0;
  u32 first_instance = 0;
};

struct DrawIndexedArguments {
  u32 constant = 0;
  u32 indices = 0;
  u32 instances = 1;
  u32 first_index = 0;
  i32 vertex_offset = 0;
  u32 first_instance = 0;
};

struct BatchedArguments {
  u32 indices = 0;
  u32 instances = 1;
  u32 first_index = 0;
  i32 vertex_offset = 0;
  u32 first_instance = 0;
};

struct MeshArguments {
  u32 constant = 0;
  u32 x = 0;
  u32 y = 1;
  u32 z = 1;
};

struct DispatchArguments {
  u32 x = 0;
  u32 y = 1;
  u32 z = 1;
};

/// Runs compute shaders.
class ComputePass : public Pass {
public:
  /// Like RenderPass::bind().
  bool bind(Pipeline pipeline);
  void dispatch(u32 x, u32 y = 1, u32 z = 1);
  /// Run with DispatchArguments that the GPU wrote.
  void dispatch_indirect(Buffer arguments, u64 offset = 0);
  /// Use a ray tracing pipeline for trace().
  bool bind(RayPipeline pipeline);
  /// Start one ray generation shader for each point of a grid. The number picks one of RayPipelineDesc::generation.
  void trace(u32 x, u32 y = 1, u32 z = 1, u32 generation = 0);
  /// Use a work graph for dispatch_graph().
  bool bind(WorkGraph graph);

  /// Start the first node of the graph once for each record. Nodes without input ignore what the records hold.
  template <class T>
  void dispatch_graph(std::span<const T> records)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    start_graph(records.data(), static_cast<u32>(records.size()), sizeof(T));
  }

  /// Fill every level and layer of a texture with storage.
  void clear(Texture texture, std::array<f32, 4> value = {});
  void clear(Texture texture, std::array<u32, 4> value);
  /// Forget what a feedback texture recorded. Needed before its first use too.
  void clear_feedback(Texture feedback);
  /// Finish writes to a buffer or texture before later dispatches of this same pass use it.
  void storage_barrier(Buffer buffer);
  void storage_barrier(Texture texture);

private:
  using Pass::Pass;
  friend class Frame;

  void start_graph(const void *records, u32 count, u32 stride);
};

/// Copies between buffers and textures.
class CopyPass : public Pass {
public:
  void copy(Buffer source, Buffer destination, u64 size, u64 source_offset = 0, u64 destination_offset = 0);
  /// Copy one region between textures whose formats have the same size. Sizes come from the source.
  void copy(Texture source, const TextureRegion &from, Texture destination, const TextureRegion &to);
  /// Turn what shaders recorded into an r8_uint texture with one texel for each region: the finest level that was
  /// wanted there, or 255 for none. Declare them as resolve_source and
  /// resolve_destination.
  void read_feedback(Texture feedback, Texture destination);
  void write(Buffer destination, std::span<const std::byte> data, u64 offset = 0);
  /// Rows follow each other without gaps unless a pitch is given.
  void write(Texture destination, const TextureRegion &region, std::span<const std::byte> data, u32 row_pitch = 0);

private:
  using Pass::Pass;
  friend class Frame;
};

} // namespace dazzle
