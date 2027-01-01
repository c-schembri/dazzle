#include "texture_file.hpp"
#include <dazzle/streaming/textures.hpp>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace dazzle {

namespace detail {

namespace {

constexpr u32 file_mark = 0x58545a44; // DZTX
constexpr u32 file_version = 1;
/// Bytes of a chunk before packing, about.
constexpr u32 chunk_size = 4u << 20;
/// Smaller ones are not worth packing.
constexpr u32 smallest_squeezed = 64u << 10;
constexpr u32 size_limit = 16384;

/// The start of a file. The chunks follow, and then their data. Numbers are little-endian, and the format is the number
/// of a Format.
struct FileHeader {
  u32 mark = file_mark;
  u32 version = file_version;
  u32 format = 0;
  u32 width = 0;
  u32 height = 0;
  u32 mips = 0;
  u32 chunks = 0;
  u32 unused = 0;
};

static_assert(sizeof(TextureChunk) == 40);

/// FNV-1a.
u64 checksum(std::span<const std::byte> data)
{
  u64 out = 0xcbf29ce484222325;
  for (auto value : data) {
    out = (out ^ static_cast<u64>(value)) * 0x100000001b3;
  }
  return out;
}

std::filesystem::path native_path(std::string_view path)
{
  return std::u8string(path.begin(), path.end());
}

u32 level_size(u32 size, u32 mip)
{
  return std::max(size >> mip, 1u);
}

/// Every level divided into rows, without places in the file.
std::vector<TextureChunk> divide(Format format, u32 width, u32 height, u32 mips)
{
  std::vector<TextureChunk> out;
  auto block = format_info(format).block;
  for (u32 mip = 0; mip < mips; ++mip) {
    auto level_width = level_size(width, mip);
    auto level_height = level_size(height, mip);
    auto pitch = row_layout(format, level_width, 1).pitch;
    auto step = std::max(chunk_size / pitch, 1u) * block;
    for (u32 y = 0; y < level_height; y += step) {
      auto rows = std::min(step, level_height - y);
      auto raw = static_cast<u32>(row_layout(format, level_width, rows).size());
      out.push_back({.raw_size = raw, .mip = mip, .y = y, .height = rows});
    }
  }
  return out;
}

bool valid_size(Format format, u32 width, u32 height, u32 mips)
{
  auto info = format_info(format);
  return info.bytes && !info.depth && width && height && width <= size_limit && height <= size_limit &&
    width % info.block == 0 && height % info.block == 0 && mips &&
    mips <= static_cast<u32>(std::bit_width(std::max(width, height)));
}

} // namespace

RowLayout row_layout(Format format, u32 width, u32 height) noexcept
{
  auto info = format_info(format);
  auto blocks = [&](u32 size) {
    return (size + info.block - 1) / info.block;
  };
  RowLayout out{.rows = blocks(height), .row_size = blocks(width) * info.bytes};
  out.pitch = (out.row_size + pitch_alignment - 1) / pitch_alignment * pitch_alignment;
  return out;
}

Result<TextureFile> read_header(std::string_view path)
{
  std::ifstream file(native_path(path), std::ios::binary);
  if (!file) {
    return fail(Errc::not_found);
  }
  file.seekg(0, std::ios::end);
  auto file_size = static_cast<u64>(file.tellg());
  file.seekg(0);
  FileHeader header;
  file.read(reinterpret_cast<char *>(&header), sizeof(header));
  auto format = static_cast<Format>(header.format);
  bool valid = file && header.mark == file_mark && header.version == file_version &&
    header.format < static_cast<u32>(Format::count) && valid_size(format, header.width, header.height, header.mips);
  if (!valid) {
    return fail(Errc::io_error);
  }
  TextureFile
    out{format, header.width, header.height, header.mips, divide(format, header.width, header.height, header.mips)};
  if (out.chunks.size() != header.chunks) {
    return fail(Errc::io_error);
  }
  // Only where the data lies is up to the file. Everything else has to be what it must be.
  auto expected = out.chunks;
  file.read(
    reinterpret_cast<char *>(out.chunks.data()),
    static_cast<std::streamsize>(out.chunks.size() * sizeof(TextureChunk)));
  if (!file) {
    return fail(Errc::io_error);
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    auto &chunk = out.chunks[i];
    auto &wanted = expected[i];
    bool same = chunk.raw_size == wanted.raw_size && chunk.mip == wanted.mip && chunk.y == wanted.y &&
      chunk.height == wanted.height;
    bool inside = chunk.size && chunk.offset <= file_size && chunk.size <= file_size - chunk.offset;
    bool sized = chunk.squeezed ? chunk.squeezed == 1 && chunk.size < chunk.raw_size : chunk.size == chunk.raw_size;
    if (!same || !inside || !sized) {
      return fail(Errc::io_error);
    }
  }
  return out;
}

Result<std::vector<std::byte>> read_chunk(std::string_view path, const TextureChunk &chunk)
{
  std::ifstream file(native_path(path), std::ios::binary);
  std::vector<std::byte> data(chunk.size);
  file.seekg(static_cast<std::streamoff>(chunk.offset));
  file.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size()));
  if (!file || checksum(data) != chunk.checksum) {
    return fail(Errc::io_error);
  }
  return chunk.squeezed ? unsqueeze(data, chunk.raw_size) : Result<std::vector<std::byte>>{std::move(data)};
}

} // namespace detail

Result<void> write_texture(std::string_view path, const TextureFileDesc &desc)
{
  using namespace detail;
  auto mips = static_cast<u32>(desc.levels.size());
  if (!valid_size(desc.format, desc.width, desc.height, mips)) {
    return fail(Errc::invalid_argument);
  }
  for (u32 mip = 0; mip < mips; ++mip) {
    auto rows = row_layout(desc.format, level_size(desc.width, mip), level_size(desc.height, mip));
    if (desc.levels[mip].size() != std::size_t{rows.rows} * rows.row_size) {
      return fail(Errc::invalid_argument);
    }
  }
  auto chunks = divide(desc.format, desc.width, desc.height, mips);
  auto block = format_info(desc.format).block;
  std::vector<std::vector<std::byte>> parts(chunks.size());
  std::mutex mutex;
  Result<void> result;
  parallel_for(desc.workers, static_cast<u32>(chunks.size()), [&](u32 i) {
    auto &chunk = chunks[i];
    auto rows = row_layout(desc.format, level_size(desc.width, chunk.mip), chunk.height);
    auto *from = desc.levels[chunk.mip].data() + std::size_t{chunk.y} / block * rows.row_size;
    std::vector<std::byte> raw(chunk.raw_size);
    for (u32 row = 0; row < rows.rows; ++row) {
      std::memcpy(raw.data() + std::size_t{row} * rows.pitch, from + std::size_t{row} * rows.row_size, rows.row_size);
    }
    if (desc.squeeze && raw.size() >= smallest_squeezed) {
      auto packed = squeeze(raw);
      if (!packed) {
        std::scoped_lock lock(mutex);
        result = fail(packed.error());
        return;
      }
      // Unpacking has to be worth it.
      if (packed->size() < raw.size() / 20 * 19) {
        raw = std::move(*packed);
        chunk.squeezed = 1;
      }
    }
    chunk.size = static_cast<u32>(raw.size());
    chunk.checksum = checksum(raw);
    parts[i] = std::move(raw);
  });
  if (!result) {
    return result;
  }

  u64 offset = sizeof(FileHeader) + chunks.size() * sizeof(TextureChunk);
  for (auto &chunk : chunks) {
    chunk.offset = offset;
    offset += chunk.size;
  }
  FileHeader header{
    .format = static_cast<u32>(desc.format),
    .width = desc.width,
    .height = desc.height,
    .mips = mips,
    .chunks = static_cast<u32>(chunks.size()),
  };
  std::ofstream file(native_path(path), std::ios::binary | std::ios::trunc);
  auto write = [&](const void *data, std::size_t size) {
    file.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
  };
  write(&header, sizeof(header));
  write(chunks.data(), chunks.size() * sizeof(TextureChunk));
  for (auto &part : parts) {
    write(part.data(), part.size());
  }
  file.close();
  return file ? Result<void>{} : fail(Errc::io_error);
}

} // namespace dazzle
