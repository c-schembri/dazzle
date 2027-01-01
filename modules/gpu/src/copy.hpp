#pragma once

#include "format.hpp"

namespace dazzle::detail {

/// Layout of one texture region in a buffer, where the GPU wants every row to start at a multiple of 256 bytes.
struct TextureCopy {
  TextureRegion region;
  FormatInfo format;
  DXGI_FORMAT native = DXGI_FORMAT_UNKNOWN;
  u32 row_size = 0;
  u32 rows = 0;
  u32 source_pitch = 0;
  u32 pitch = 0;
  u64 size = 0;

  /// Fill in the sizes. Returns false if the region does not fit the texture or the data.
  bool plan(const TextureDesc &desc, const TextureRegion &wanted, u64 bytes, u32 row_pitch);
  void write(std::byte *to, std::span<const std::byte> from) const;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint(u64 offset) const;
  void record(ID3D12GraphicsCommandList *list, ID3D12Resource *texture, u32 index, ID3D12Resource *source, u64 offset)
    const;
};

/// Replace zero sizes by what is left of the mip level.
TextureRegion complete(const TextureDesc &desc, TextureRegion region);

} // namespace dazzle::detail
