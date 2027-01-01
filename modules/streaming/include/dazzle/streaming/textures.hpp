#pragma once

#include <dazzle/gpu/device.hpp>
#include <dazzle/workers.hpp>
#include <span>

namespace dazzle {

/// What write_texture() puts into a file. Most of it comes straight from a CompressedImage.
struct TextureFileDesc {
  Format format = Format::bc7_srgb;
  u32 width = 0;
  u32 height = 0;
  /// From the largest level down to a single texel or any earlier end, each without gaps between rows.
  std::span<const std::vector<std::byte>> levels;
  /// Pack the data. It then loads about as fast and takes less room.
  bool squeeze = true;
  /// Divide the work among these.
  Workers workers;
};

/// Write a texture that a TextureStreamer can load in parts. Blocks. Thread-safe.
Result<void> write_texture(std::string_view path, const TextureFileDesc &desc);

struct TextureStreamerOptions {
  /// Video memory for all textures together. Only their smallest levels may exceed it.
  u64 budget = 1ull << 30;
  /// Bytes that may be on their way at once.
  u64 in_flight = 64ull << 20;
  /// Keep asking for what was wanted last for so many updates after nobody wants it any more.
  u32 patience = 60;
  /// See StorageOptions::unpack_on_gpu.
  bool unpack_on_gpu = true;
};

struct TextureStreamerStats {
  u32 textures = 0;
  /// Levels that are on their way.
  u32 loading = 0;
  /// Textures that show less than what was wanted.
  u32 waiting = 0;
  /// Textures whose files could not be read any further. They keep what they have.
  u32 failed = 0;
  /// Video memory for everything but the smallest levels.
  u64 used = 0;
  /// Bytes of video memory filled so far.
  u64 loaded = 0;
};

/// Keeps those levels of many textures in video memory that the program needs now, within a budget. Small levels are
/// always there, so that every texture can be drawn at any time, at worst blurred.
///
/// open(), close() and want() may be called on any thread. Call update() once for each frame on the thread that draws,
/// before it asks for Device::sampled(). The Device must outlive it.
class TextureStreamer {
public:
  /// Needs Capabilities::sparse_textures.
  static Result<TextureStreamer> create(Device &device, const TextureStreamerOptions &options = {});
  /// Waits for what is being read, and destroys all textures.
  ~TextureStreamer();
  TextureStreamer(TextureStreamer &&) noexcept;
  TextureStreamer &operator=(TextureStreamer &&) noexcept;

  /// Open a file of write_texture() and load its smallest levels. Blocks for as long as that takes. Fails with
  /// Errc::io_error for anything that is not such a file.
  Result<Texture> open(std::string_view path);
  /// Destroy a texture. Use this instead of Device::destroy().
  void close(Texture texture);

  /// Say how many texels across its larger side a texture needs, so that none is stretched over several pixels:
  /// Renderer::texels() knows. The largest number between two updates counts.
  void want(Texture texture, f32 texels);

  /// Show what has arrived, start to load what is wanted, and drop what was not wanted for longest if there is no room.
  Result<void> update();

  /// The finest level that is there.
  u32 level(Texture texture) const;
  TextureStreamerStats stats() const;

private:
  struct Impl;

  explicit TextureStreamer(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
