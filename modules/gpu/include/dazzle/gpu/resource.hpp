#pragma once

#include <dazzle/list.hpp>
#include <dazzle/gpu/format.hpp>
#include <dazzle/handle.hpp>
#include <array>
#include <cstring>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dazzle {

using Texture = Handle<struct TextureTag>;
using Buffer = Handle<struct BufferTag>;
using Pipeline = Handle<struct PipelineTag>;

/// Every mip level or layer from the first one on.
inline constexpr u32 all = ~0u;
/// An index into the global descriptor table that names nothing. The table has an empty view there, because a card may
/// fetch a view before the branch that keeps a shader from using it, and was lost over an index outside of the table.
inline constexpr u32 no_index = 262143;
/// A number of anything else that names nothing, such as a place in a buffer. Never use it on the descriptor table.
inline constexpr u32 no_place = ~0u;

enum class TextureKind : u8 {
  flat,
  /// Six layers for each cube.
  cube,
  volume,
};

struct TextureDesc {
  TextureKind kind = TextureKind::flat;
  Format format = Format::rgba8_unorm;
  u32 width = 1;
  u32 height = 1;
  /// Slices of a volume. Otherwise 1.
  u32 depth = 1;
  /// Elements of an array. Counts faces for cubes, so it is a multiple of 6.
  u32 layers = 1;
  /// Zero makes every level down to a single texel.
  u32 mips = 1;
  /// Samples for each pixel: 1, 2, 4 or 8.
  u32 samples = 1;
  /// Passes may draw into it. Implied by depth formats.
  bool target = false;
  /// Shaders may write to it.
  bool storage = false;
  /// Reserve only addresses. Nothing has memory until Device::map_tiles().
  bool sparse = false;
  /// Device::evict() can take it out of video memory for a while.
  bool evictable = false;
  /// Clearing to these values is fastest.
  std::array<f32, 4> clear_color{};
  /// Zero suits depth that runs from 1 up close to 0 far away, which keeps the most precision.
  f32 clear_depth = 0;
  /// Shown by debuggers.
  std::string name;
};

enum class Memory : u8 {
  /// Fast for the GPU and out of reach for the CPU. Fill it with Device::upload() or a copy pass.
  gpu,
  /// Written by the CPU through Device::mapped() and read by the GPU over the bus. For small data that changes often.
  upload,
  /// Written by the GPU and read by the CPU.
  readback,
};

struct BufferDesc {
  u64 size = 0;
  /// Size of one element for StructuredBuffer. Zero makes it a ByteAddressBuffer in shaders.
  u32 stride = 0;
  Memory memory = Memory::gpu;
  /// Shaders may write to it.
  bool storage = false;
  /// Device::evict() can take it out of video memory for a while.
  bool evictable = false;
  std::string name;
};

/// Part of a texture. The default means all of it.
struct TextureRange {
  u32 mip = 0;
  u32 mips = all;
  u32 layer = 0;
  u32 layers = all;

  friend bool operator==(const TextureRange &, const TextureRange &) = default;
};

enum class Filter : u8 {
  nearest,
  linear,
  anisotropic,
};

enum class Wrap : u8 {
  repeat,
  mirror,
  clamp,
  /// Reads zero outside the texture.
  border,
};

enum class Compare : u8 {
  never,
  less,
  equal,
  less_equal,
  greater,
  not_equal,
  greater_equal,
  always,
};

struct SamplerDesc {
  Filter filter = Filter::linear;
  Wrap wrap = Wrap::repeat;
  /// Compare with a reference value, as for shadow maps. Compare::never samples normally.
  Compare compare = Compare::never;
  f32 mip_bias = 0;
  f32 minimum_mip = 0;
  f32 maximum_mip = 1000;
  u32 anisotropy = 8;

  friend bool operator==(const SamplerDesc &, const SamplerDesc &) = default;
};

/// A rectangle of one mip level and layer. Zero sizes reach to the edge.
struct TextureRegion {
  u32 mip = 0;
  u32 layer = 0;
  u32 x = 0;
  u32 y = 0;
  u32 z = 0;
  u32 width = 0;
  u32 height = 0;
  u32 depth = 0;
};

/// How a pass uses something. Reading uses may be combined in one pass; writing ones may not.
enum class Access : u8 {
  /// Read by any shader.
  sampled,
  /// Written, and perhaps read, by shaders.
  storage,
  copy_source,
  copy_destination,
  /// Of CopyPass::read_feedback().
  resolve_source,
  resolve_destination,
  /// Arguments of indirect draws and dispatches.
  indirect,
  vertices,
  indices,
  /// Read-only depth test. Combine with sampled to also read it in the shader.
  depth_read,
  /// Coarse shading rates of a render pass.
  shading_rate,
  /// Hit by rays. For Device::buffer() of a RayScene.
  rays,
};

/// One thing that a pass reads or writes. Dazzle turns these into the synchronization that the GPU needs, so leaving
/// one out is a bug. Validation reports most of them. Render targets are named in their own place instead.
struct Use {
  Use(Texture texture, Access access, TextureRange range = {}) : texture(texture), range(range), access(access)
  {
  }

  Use(Buffer buffer, Access access) : buffer(buffer), access(access)
  {
  }

  Texture texture;
  Buffer buffer;
  TextureRange range;
  Access access;
};

/// What a pass uses. Almost every pass finds room without the heap.
using Uses = List<Use, 24>;

} // namespace dazzle
