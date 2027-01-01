#pragma once

#include <dazzle/gpu/pass.hpp>
#include <dazzle/result.hpp>

namespace dazzle {

class Swapchain;

namespace detail {

struct FrameState;
struct DeviceState;

} // namespace detail

/// A promise of data from the GPU. Ask Device::read() for it once the frame has finished.
struct Readback {
  u64 id = 0;
};

/// The work of one frame. One thread makes the passes; they may then be recorded elsewhere. Passes run in the order
/// they were made, and each sees everything that earlier ones wrote.
class Frame {
public:
  Frame(Frame &&other) noexcept;
  Frame &operator=(Frame &&) = delete;
  /// Submits what was recorded, if Device::submit() has not.
  ~Frame();

  /// Counts up by one for each frame, from 1.
  u64 number() const noexcept;

  /// The picture that the swap chain shows next, after adapting to a new window size. Empty while the window is
  /// minimized. Submitting the frame presents it.
  Result<Texture> acquire(Swapchain &swapchain);

  RenderPass render(const RenderPassDesc &desc);
  /// The same pass in pieces for several threads. They run in this order, as if one thread had recorded them.
  std::vector<RenderPass> render_parallel(const RenderPassDesc &desc, u32 pieces);
  ComputePass compute(const PassDesc &desc);
  CopyPass copy(const PassDesc &desc);

  /// Fill the smaller levels of a texture from its first one. It needs storage. Colours are averaged as light. Levels
  /// of cut-out textures such as leaves lose their thin parts far away; keep_coverage raises the alpha a little in each
  /// level to make up for it.
  void generate_mips(Texture texture, bool keep_coverage = false);

  /// Build meshes so that rays can hit them. Their buffers may have been written by earlier passes.
  void build(std::span<const RayMesh> meshes, bool async = false);
  /// Follow vertices that moved, for meshes that are updatable and were built before.
  void update(std::span<const RayMesh> meshes, bool async = false);
  /// Move meshes that are compactable into memory of just the right size. That size is known a few frames after they
  /// were built, so call this every frame until nothing is left to do. Returns how many moved. Scenes that place those
  /// must be built again before rays use them.
  u32 compact(std::span<const RayMesh> meshes, bool async = false);
  /// Place built meshes in a scene, which replaces everything in it. Do this whenever something moved.
  void build(RayScene scene, std::span<const RayInstance> instances, bool async = false);

  /// Memory for data that changes every frame, aligned for every use. Thread-safe.
  FrameMemory allocate(std::size_t size, std::size_t alignment = 256);

  /// Copy a value for Pass::uniforms(). Thread-safe.
  template <class T>
  u64 uniforms(const T &value)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    auto memory = allocate(sizeof(T));
    std::memcpy(memory.bytes.data(), &value, sizeof(T));
    return memory.address;
  }

  /// Copy elements into memory of this frame and return the index of a StructuredBuffer. Thread-safe.
  template <class T>
  u32 structured(std::span<const T> elements)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    return structured_bytes(std::as_bytes(elements), sizeof(T));
  }

  /// Copy bytes, whose number is rounded up to a multiple of 4, and return the index of a ByteAddressBuffer.
  /// Thread-safe.
  u32 raw(std::span<const std::byte> bytes);

  /// Copy one level of a texture, or part of a buffer, back to the CPU.
  Readback read_back(Texture texture, u32 mip = 0, u32 layer = 0);
  Readback read_back(Buffer buffer, u64 offset = 0, u64 size = ~0ull);

  /// A texture that only this frame needs. Its content starts out undefined, so clear or discard it first. After
  /// release(), later temporaries of the frame may use the same memory.
  Result<Texture> temporary(const TextureDesc &desc);
  void release(Texture temporary);

private:
  friend class Device;
  friend class Swapchain;

  explicit Frame(detail::FrameState *state) noexcept : state_(state)
  {
  }

  void build_meshes(std::span<const RayMesh> meshes, bool update, bool async);
  Result<void> finish();
  u32 structured_bytes(std::span<const std::byte> bytes, u32 stride);

  detail::FrameState *state_ = nullptr;
};

} // namespace dazzle
