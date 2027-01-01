#pragma once

#include <dazzle/gpu/format.hpp>
#include <dazzle/result.hpp>
#include <span>
#include <string_view>
#include <vector>

namespace dazzle {

/// Write a picture as a PNG file, as for a screenshot. Takes the bytes of Device::read() for rgba8 and bgra8 formats;
/// alpha is left out. Blocks, so call it from a worker while frames run. Thread-safe.
Result<void> save_png(
  std::string_view path,
  std::span<const std::byte> pixels,
  u32 width,
  u32 height,
  Format format = Format::rgba8_srgb);

/// Pixels in rgba8_srgb without gaps between rows.
struct Image {
  u32 width = 0;
  u32 height = 0;
  std::vector<std::byte> pixels;
};

/// Read a PNG, JPEG, BMP, GIF, TIFF or any other file that Windows has a decoder for. Blocks. Thread-safe.
Result<Image> load_image(std::string_view path);
/// The same for a file that is already in memory.
Result<Image> load_image(std::span<const std::byte> file);

} // namespace dazzle
