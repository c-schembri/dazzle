#pragma once

#include <dazzle/types.hpp>

namespace dazzle {

/// Layout of a texel. Depth formats can also be sampled. Any format with _srgb stores colours for the eye and works
/// with linear light in shaders.
enum class Format : u8 {
  none,
  r8_unorm,
  rg8_unorm,
  rgba8_unorm,
  rgba8_srgb,
  rgba8_snorm,
  rgba8_uint,
  bgra8_unorm,
  bgra8_srgb,
  rgb10a2_unorm,
  rg11b10_float,
  rgb9e5_float,
  r8_uint,
  r16_unorm,
  r16_snorm,
  r16_uint,
  r16_float,
  rg16_unorm,
  rg16_snorm,
  rg16_uint,
  rg16_float,
  rgba16_unorm,
  rgba16_snorm,
  rgba16_uint,
  rgba16_float,
  r32_uint,
  r32_float,
  rg32_uint,
  rg32_float,
  rgb32_float,
  rgba32_uint,
  rgba32_float,
  bc1_unorm,
  bc1_srgb,
  bc2_unorm,
  bc2_srgb,
  bc3_unorm,
  bc3_srgb,
  bc4_unorm,
  bc4_snorm,
  bc5_unorm,
  bc5_snorm,
  bc6h_float,
  bc6h_unsigned_float,
  bc7_unorm,
  bc7_srgb,
  d16_unorm,
  d32_float,
  d32_float_s8_uint,
  count,
};

struct FormatInfo {
  /// Bytes of one texel, or of one 4 by 4 block for the compressed formats.
  u32 bytes = 0;
  /// Texels along the side of a block: 4 for compressed formats, otherwise 1.
  u32 block = 1;
  bool depth = false;
  bool stencil = false;
  bool srgb = false;
};

FormatInfo format_info(Format format) noexcept;

/// Mip levels down to a single texel.
u32 full_mip_count(u32 width, u32 height, u32 depth = 1) noexcept;

} // namespace dazzle
