#pragma once

#include <dazzle/gpu/device.hpp>
#include <dazzle/gpu/image.hpp>
#include <dazzle/workers.hpp>

namespace dazzle {

struct CompressOptions {
  /// - bc7: colours with or without alpha, at 1 byte per pixel. The best choice for most.
  /// - bc1: colours without alpha, at half a byte.
  /// - bc3: colours with alpha, at 1 byte. Faster to make than bc7, and worse.
  /// - bc4: red only, at half a byte.
  /// - bc5: red and green, at 1 byte, as for normal maps.
  ///
  /// Each as unorm, and those with colours also as srgb. Anything else is refused.
  Format format = Format::bc7_srgb;
  /// Make every smaller level too. With an srgb format they average light, and otherwise numbers.
  bool mips = true;
  /// Divide the work among these. Without them the calling thread does it all.
  Workers workers;
};

/// What a texture holds, ready for Device::upload() or a file.
struct CompressedImage {
  Format format = Format::bc7_srgb;
  u32 width = 0;
  u32 height = 0;
  /// From the largest level to the smallest.
  std::vector<std::vector<std::byte>> levels;
};

/// Squeeze a picture into blocks that GPUs read directly, which take a quarter of the memory or less. Width and height
/// must be multiples of 4. Slow, so do it once and keep the result, rather than each time a program starts. Blocks.
/// Thread-safe.
Result<CompressedImage> compress(const Image &image, const CompressOptions &options = {});

/// Make a texture of it and upload every level. Thread-safe.
Result<Texture> create_texture(Device &device, const CompressedImage &image, std::string name = {});

} // namespace dazzle
