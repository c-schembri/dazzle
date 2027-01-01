#pragma once

#include <dazzle/gpu/format.hpp>
#include <dazzle/result.hpp>
#include <dazzle/streaming/storage.hpp>
#include <algorithm>
#include <string_view>
#include <vector>

namespace dazzle::detail {

/// Rows of texture data begin at multiples of this, in files and for Direct3D.
constexpr u32 pitch_alignment = 256;

/// Some rows of a level. A large level has several, so that none needs more than a part of the staging memory.
struct TextureChunk {
  u64 offset = 0;
  u32 size = 0;
  u32 raw_size = 0;
  u32 mip = 0;
  /// In texels.
  u32 y = 0;
  u32 height = 0;
  u32 squeezed = 0;
  /// Of the data as it is in the file. Only what the CPU reads is compared with it.
  u64 checksum = 0;
};

struct TextureFile {
  Format format = Format::none;
  u32 width = 0;
  u32 height = 0;
  u32 mips = 0;
  /// Level by level, and from top to bottom in each.
  std::vector<TextureChunk> chunks;
};

/// How the rows of a region lie in memory.
struct RowLayout {
  u32 rows = 0;
  u32 row_size = 0;
  u32 pitch = 0;

  /// Without the gap after the last row.
  u64 size() const
  {
    return u64{pitch} * (rows - 1) + row_size;
  }
};

RowLayout row_layout(Format format, u32 width, u32 height) noexcept;

/// Read what a file of write_texture() begins with. Checks everything, because files may be damaged.
Result<TextureFile> read_header(std::string_view path);
/// Read and unpack one part on the CPU.
Result<std::vector<std::byte>> read_chunk(std::string_view path, const TextureChunk &chunk);

} // namespace dazzle::detail
