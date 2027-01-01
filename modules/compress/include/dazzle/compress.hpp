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
  /// Each as unorm, and those with colours also as srgb. Anything else is refused, and HDR pictures have a compress()
  /// of their own.
  Format format = Format::bc7_srgb;
  /// Make every smaller level too. With an srgb format they average light, and otherwise numbers.
  bool mips = true;
  /// Divide the work among these. Without them the calling thread does it all.
  Workers workers;
};

/// Light without a limit: red, green and blue, without gaps between rows.
struct HdrImage {
  u32 width = 0;
  u32 height = 0;
  std::vector<std::array<f32, 3>> pixels;
};

struct HdrCompressOptions {
  /// Both take 1 byte per pixel, where three half floats would take 6. bc6h_unsigned_float is for light, and bc6h_float
  /// also holds numbers below zero.
  Format format = Format::bc6h_unsigned_float;
  /// Make every smaller level too, from the average of the light.
  bool mips = true;
  /// As for CompressOptions.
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

/// The same for light, as for skies and lamps. Numbers beyond 65504 become that, and those that are none become 0. Much
/// slower than other formats. Blocks. Thread-safe.
Result<CompressedImage> compress(const HdrImage &image, const HdrCompressOptions &options = {});

/// Make a texture of it and upload every level. Thread-safe.
Result<Texture> create_texture(Device &device, const CompressedImage &image, std::string name = {});

} // namespace dazzle
