#pragma once

#include <dazzle/gpu/device.hpp>
#include <span>

namespace dazzle {

using StorageFile = Handle<struct StorageFileTag>;

enum class Compression : u8 {
  none,
  /// Made by squeeze(). The GPU unpacks it.
  gdeflate,
};

/// A part of a file.
struct FileRange {
  StorageFile file;
  u64 offset = 0;
  /// Bytes in the file.
  u32 size = 0;
  /// Bytes after unpacking. Ignored without compression.
  u32 raw_size = 0;
  Compression compression = Compression::none;
};

struct StorageOptions {
  /// Memory for data on its way. No single read may be larger, before or after unpacking.
  u32 staging_size = 64u << 20;
  /// Unpack on the GPU. Damaged data can then make the GPU stop responding, while the CPU reports an error, so turn
  /// this off for files that anyone may have changed. All Storages of a program share the setting of the first one.
  bool unpack_on_gpu = true;
};

/// Reads files straight into video memory with DirectStorage, without the program touching the data. DirectStorage runs
/// some threads of its own for this.
///
/// Every function may be called on any thread. The Device must outlive it.
class Storage {
public:
  static Result<Storage> create(Device &device, const StorageOptions &options = {});
  /// Waits for everything that was submitted.
  ~Storage();
  Storage(Storage &&) noexcept;
  Storage &operator=(Storage &&) noexcept;

  Result<StorageFile> open(std::string_view path);
  /// All reads from it must have finished.
  void close(StorageFile file);

  /// Ask for data. Nothing starts before submit(), and nobody may use or destroy the destination until that has
  /// finished. New tiles of sparse textures need Device::tiles_ready() first.
  void read(const FileRange &from, Buffer to, u64 offset = 0);
  /// Rows of the data begin at multiples of 256 bytes. A region without a size means the whole level.
  void read(const FileRange &from, Texture to, const TextureRegion &region = {});
  void read(const FileRange &from, std::span<std::byte> to);

  /// Start every read so far, and return a ticket for asking about them.
  u64 submit();
  /// Whether those reads are over, with the first error if there was one. Empty while they run. Frames that begin after
  /// that may use the data.
  std::optional<Result<void>> finished(u64 ticket);
  /// Block until they are over.
  Result<void> wait(u64 ticket);

private:
  struct Impl;

  explicit Storage(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

/// Pack data for Compression::gdeflate, as small as it gets. Slow, so do it when a program is built and not when it
/// runs. Thread-safe.
Result<std::vector<std::byte>> squeeze(std::span<const std::byte> data);
/// Unpack it on the CPU. Keep a checksum of data that may be damaged: this notices only some of it, and then fails with
/// Errc::io_error. Thread-safe.
Result<std::vector<std::byte>> unsqueeze(std::span<const std::byte> data, u32 raw_size);

} // namespace dazzle
