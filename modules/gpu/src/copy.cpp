#include "copy.hpp"
#include <algorithm>

namespace dazzle::detail {

TextureRegion complete(const TextureDesc &desc, TextureRegion region)
{
  auto rest = [&](u32 size, u32 start, u32 wanted) {
    auto level = std::max(1u, size >> region.mip);
    return wanted ? wanted : level - std::min(level, start);
  };
  region.width = rest(desc.width, region.x, region.width);
  region.height = rest(desc.height, region.y, region.height);
  region.depth = rest(desc.depth, region.z, region.depth);
  return region;
}

bool TextureCopy::plan(const TextureDesc &desc, const TextureRegion &wanted, u64 bytes, u32 row_pitch)
{
  if (wanted.mip >= desc.mips || wanted.layer >= desc.layers) {
    return false;
  }
  region = complete(desc, wanted);
  auto &known = native_format(desc.format);
  format = known.info;
  native = known.info.depth ? known.typeless : known.view;
  auto fits = [&](u32 size, u32 start, u32 length) {
    return length && static_cast<u64>(start) + length <= std::max(1u, size >> region.mip) && start % format.block == 0;
  };
  bool inside = fits(desc.width, region.x, region.width) && fits(desc.height, region.y, region.height) &&
    region.depth && region.z + region.depth <= std::max(1u, desc.depth >> region.mip);
  if (!inside) {
    return false;
  }
  row_size = (region.width + format.block - 1) / format.block * format.bytes;
  rows = (region.height + format.block - 1) / format.block;
  source_pitch = row_pitch ? row_pitch : row_size;
  pitch = (row_size + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
  size = static_cast<u64>(pitch) * rows * region.depth;
  auto needed = static_cast<u64>(source_pitch) * (static_cast<u64>(rows) * region.depth - 1) + row_size;
  return source_pitch >= row_size && bytes >= needed;
}

void TextureCopy::write(std::byte *to, std::span<const std::byte> from) const
{
  for (u32 row = 0; row < rows * region.depth; ++row) {
    std::memcpy(to + static_cast<u64>(row) * pitch, from.data() + static_cast<u64>(row) * source_pitch, row_size);
  }
}

D3D12_PLACED_SUBRESOURCE_FOOTPRINT TextureCopy::footprint(u64 offset) const
{
  auto blocks = [&](u32 size) {
    return (size + format.block - 1) / format.block * format.block;
  };
  return {offset, {native, blocks(region.width), blocks(region.height), region.depth, pitch}};
}

void TextureCopy::record(
  ID3D12GraphicsCommandList *list,
  ID3D12Resource *texture,
  u32 index,
  ID3D12Resource *source,
  u64 offset) const
{
  D3D12_TEXTURE_COPY_LOCATION to{texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
  to.SubresourceIndex = index;
  D3D12_TEXTURE_COPY_LOCATION from{source, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
  from.PlacedFootprint = footprint(offset);
  list->CopyTextureRegion(&to, region.x, region.y, region.z, &from, nullptr);
}

} // namespace dazzle::detail
