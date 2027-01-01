#include "texture_file.hpp"
#include <dazzle/streaming/textures.hpp>
#include <dazzle/log.hpp>
#include <algorithm>
#include <cmath>
#include <deque>
#include <format>
#include <mutex>

namespace dazzle {

using detail::require;

namespace {

constexpr u64 tile_bytes = 64u << 10;

/// A level on its way. It gets its memory first, and then its content.
struct Loading {
  u32 mip = 0;
  u64 tiles = 0;
  /// Zero until the reads were submitted.
  u64 reads = 0;
};

struct Entry {
  Texture texture;
  StorageFile file;
  detail::TextureFile content;
  /// Levels that come and go. Those after them are always there.
  u32 streamed = 0;
  /// Bytes of memory for each of them.
  std::vector<u64> sizes;
  /// The finest level with memory, and the finest that is shown.
  u32 mapped = 0;
  u32 shown = 0;
  /// From coarse to fine, which is the order in which they are shown.
  std::deque<Loading> loading;
  /// The level that was wanted last, and when.
  u32 wanted = 0;
  u64 wanted_at = 0;
  /// The largest number of texels since the last update.
  f32 texels = 0;
  /// What the budget has room for.
  u32 goal = 0;
  bool failed = false;
  bool closing = false;
};

/// All tiles of one level.
TileRegion tiles_of(const SparseLayout &layout, const detail::TextureFile &content, u32 mip)
{
  auto count = [&](u32 size, u32 tile) {
    return (std::max(size >> mip, 1u) + tile - 1) / tile;
  };
  return {
    .mip = mip,
    .width = count(content.width, layout.tile_width),
    .height = count(content.height, layout.tile_height),
  };
}

u64 tiles_in(const TileRegion &region)
{
  return u64{region.width} * region.height;
}

} // namespace

struct TextureStreamer::Impl {
  Device &device;
  TextureStreamerOptions options;
  Storage storage;
  mutable std::mutex mutex;
  std::vector<Entry> entries;
  u64 step = 0;
  u64 used = 0;
  u64 in_flight = 0;
  u64 loaded = 0;

  Impl(Device &device, const TextureStreamerOptions &options, Storage storage)
      : device(device), options(options), storage(std::move(storage))
  {
  }

  ~Impl();
  Entry &find(Texture texture);
  Result<void> advance(Entry &entry);
  void set_goals();
  bool make_room(u64 size);
  void drop_finest(Entry &entry);
  Result<void> start(Entry &entry);
  void start_reads();
  void forget(Entry &entry);
};

TextureStreamer::Impl::~Impl()
{
  for (auto &entry : entries) {
    for (auto &level : entry.loading) {
      if (level.reads) {
        (void)storage.wait(level.reads);
      }
    }
    forget(entry);
  }
}

Entry &TextureStreamer::Impl::find(Texture texture)
{
  auto found = std::ranges::find_if(entries, [&](const Entry &entry) {
    return entry.texture == texture && !entry.closing;
  });
  require(found != entries.end(), "This texture does not belong to the TextureStreamer");
  return *found;
}

void TextureStreamer::Impl::forget(Entry &entry)
{
  for (u32 mip = entry.mapped; mip < entry.streamed; ++mip) {
    used -= entry.sizes[mip];
  }
  device.destroy(entry.texture);
  storage.close(entry.file);
}

/// Show the levels that have arrived.
Result<void> TextureStreamer::Impl::advance(Entry &entry)
{
  while (!entry.loading.empty() && entry.loading.front().reads) {
    auto &level = entry.loading.front();
    auto result = storage.finished(level.reads);
    if (!result) {
      break;
    }
    in_flight -= entry.sizes[level.mip];
    if (!*result) {
      if (result->error() == Errc::device_lost) {
        return *result;
      }
      log(LogLevel::error, std::format("Loading a part of a texture failed: {}", result->error().message()));
      entry.failed = true;
    }
    if (!entry.failed) {
      loaded += entry.sizes[level.mip];
      entry.shown = level.mip;
      device.show_from(entry.texture, entry.shown);
    }
    entry.loading.pop_front();
  }
  if (entry.failed && entry.loading.empty()) {
    while (entry.mapped < entry.shown) {
      drop_finest(entry);
    }
  }
  return {};
}

/// Take the memory of the finest level away. It must have arrived, or failed to.
void TextureStreamer::Impl::drop_finest(Entry &entry)
{
  auto mip = entry.mapped++;
  if (entry.shown < entry.mapped) {
    entry.shown = entry.mapped;
    device.show_from(entry.texture, entry.shown);
  }
  auto region = tiles_of(device.sparse_layout(entry.texture), entry.content, mip);
  device.unmap_tiles(entry.texture, std::span(&region, 1));
  used -= entry.sizes[mip];
}

/// Decide which levels the budget has room for. If not for all that are wanted, every texture gives up the same number
/// of levels, and some get one of them back.
void TextureStreamer::Impl::set_goals()
{
  auto size_from = [](const Entry &entry, u32 first) {
    u64 size = 0;
    for (auto mip = first; mip < entry.streamed; ++mip) {
      size += entry.sizes[mip];
    }
    return size;
  };
  for (auto &entry : entries) {
    if (entry.texels > 0) {
      auto side = static_cast<f32>(std::max(entry.content.width, entry.content.height));
      auto level = std::floor(std::log2(side / entry.texels));
      entry.wanted = static_cast<u32>(std::clamp(level, 0.0f, static_cast<f32>(entry.streamed)));
      entry.wanted_at = step;
      entry.texels = 0;
    } else if (entry.wanted_at + options.patience < step) {
      entry.wanted = entry.streamed;
    }
    if (entry.failed || entry.closing) {
      entry.wanted = std::max(entry.wanted, entry.shown);
    }
  }
  for (u32 less = 0; less <= 16; ++less) {
    u64 total = 0;
    for (auto &entry : entries) {
      entry.goal = std::min(entry.wanted + less, entry.streamed);
      total += size_from(entry, entry.goal);
    }
    if (total > options.budget) {
      continue;
    }
    for (auto &entry : entries) {
      if (entry.goal > entry.wanted && total + entry.sizes[entry.goal - 1] <= options.budget) {
        total += entry.sizes[--entry.goal];
      }
    }
    break;
  }
}

/// Drop levels that nobody needs until so many more bytes fit. Those that were wanted most recently go last.
bool TextureStreamer::Impl::make_room(u64 size)
{
  while (used + size > options.budget) {
    Entry *oldest = nullptr;
    for (auto &entry : entries) {
      bool spare = entry.mapped < entry.goal && entry.loading.empty();
      if (spare && (!oldest || entry.wanted_at < oldest->wanted_at)) {
        oldest = &entry;
      }
    }
    if (!oldest) {
      return false;
    }
    drop_finest(*oldest);
  }
  return true;
}

/// Give the next finer level memory.
Result<void> TextureStreamer::Impl::start(Entry &entry)
{
  auto mip = entry.mapped - 1;
  auto region = tiles_of(device.sparse_layout(entry.texture), entry.content, mip);
  auto made = device.map_tiles(entry.texture, std::span(&region, 1));
  entry.mapped = mip;
  used += entry.sizes[mip];
  if (!made) {
    drop_finest(entry);
    return made;
  }
  in_flight += entry.sizes[mip];
  entry.loading.push_back({.mip = mip, .tiles = device.tile_ticket()});
  return {};
}

/// Read the content of levels whose memory is there.
void TextureStreamer::Impl::start_reads()
{
  for (auto &entry : entries) {
    for (auto &level : entry.loading) {
      if (level.reads || !device.tiles_ready(level.tiles)) {
        continue;
      }
      for (auto &chunk : entry.content.chunks) {
        if (chunk.mip != level.mip) {
          continue;
        }
        storage.read(
          {
            .file = entry.file,
            .offset = chunk.offset,
            .size = chunk.size,
            .raw_size = chunk.raw_size,
            .compression = chunk.squeezed ? Compression::gdeflate : Compression::none,
          },
          entry.texture,
          {.mip = chunk.mip, .y = chunk.y, .height = chunk.height});
      }
      // One ticket for each level, so that one damaged file fails alone.
      level.reads = storage.submit();
    }
  }
}

Result<TextureStreamer> TextureStreamer::create(Device &device, const TextureStreamerOptions &options)
{
  if (!device.capabilities().sparse_textures) {
    return fail(Errc::unsupported_feature);
  }
  if (!options.budget || !options.in_flight) {
    return fail(Errc::invalid_argument);
  }
  auto storage = Storage::create(device, {.unpack_on_gpu = options.unpack_on_gpu});
  if (!storage) {
    return fail(storage.error());
  }
  return TextureStreamer(std::make_unique<Impl>(device, options, std::move(*storage)));
}

TextureStreamer::TextureStreamer(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

TextureStreamer::~TextureStreamer() = default;
TextureStreamer::TextureStreamer(TextureStreamer &&) noexcept = default;
TextureStreamer &TextureStreamer::operator=(TextureStreamer &&) noexcept = default;

Result<Texture> TextureStreamer::open(std::string_view path)
{
  auto &device = impl_->device;
  auto content = detail::read_header(path);
  if (!content) {
    return fail(content.error());
  }
  auto texture = device.create_texture({
    .format = content->format,
    .width = content->width,
    .height = content->height,
    .mips = content->mips,
    .sparse = true,
    .name = std::string(path),
  });
  if (!texture) {
    return fail(texture.error());
  }
  auto layout = device.sparse_layout(*texture);
  Entry entry{.texture = *texture, .content = std::move(*content), .streamed = layout.tiled_mips};
  auto give_up = [&](Error error) {
    device.destroy(*texture);
    return fail(error);
  };
  // Levels that share a few tiles are always there. So are others that are smaller than a tile, of which there is only
  // one if the card shares tiles as it should, and at least the last level.
  for (u32 mip = 0; mip < layout.tiled_mips; ++mip) {
    bool small = mip && tiles_in(tiles_of(layout, entry.content, mip - 1)) == 1;
    if (!small && mip + 1 < entry.content.mips) {
      continue;
    }
    entry.streamed = std::min(entry.streamed, mip);
    auto region = tiles_of(layout, entry.content, mip);
    if (auto made = device.map_tiles(*texture, std::span(&region, 1)); !made) {
      return give_up(made.error());
    }
  }
  for (u32 mip = 0; mip < entry.streamed; ++mip) {
    entry.sizes.push_back(tiles_in(tiles_of(layout, entry.content, mip)) * tile_bytes);
  }
  for (auto &chunk : entry.content.chunks) {
    if (chunk.mip < entry.streamed) {
      continue;
    }
    auto data = detail::read_chunk(path, chunk);
    if (!data) {
      return give_up(data.error());
    }
    auto rows = detail::row_layout(entry.content.format, std::max(entry.content.width >> chunk.mip, 1u), chunk.height);
    // The last row ends without a gap in the file, but not in an upload.
    data->resize(std::size_t{rows.rows} * rows.pitch);
    TextureRegion region{.mip = chunk.mip, .y = chunk.y, .height = chunk.height};
    if (auto filled = device.upload(*texture, *data, region, rows.pitch); !filled) {
      return give_up(filled.error());
    }
  }
  auto file = impl_->storage.open(path);
  if (!file) {
    return give_up(file.error());
  }
  entry.file = *file;
  entry.mapped = entry.streamed;
  entry.shown = entry.streamed;
  entry.wanted = entry.streamed;
  entry.goal = entry.streamed;
  device.show_from(*texture, entry.shown);
  std::scoped_lock lock(impl_->mutex);
  impl_->entries.push_back(std::move(entry));
  return texture;
}

void TextureStreamer::close(Texture texture)
{
  std::scoped_lock lock(impl_->mutex);
  impl_->find(texture).closing = true;
}

void TextureStreamer::want(Texture texture, f32 texels)
{
  std::scoped_lock lock(impl_->mutex);
  auto &entry = impl_->find(texture);
  entry.texels = std::max(entry.texels, texels);
}

Result<void> TextureStreamer::update()
{
  auto &impl = *impl_;
  std::scoped_lock lock(impl.mutex);
  ++impl.step;
  for (auto &entry : impl.entries) {
    if (auto result = impl.advance(entry); !result) {
      return result;
    }
  }
  std::erase_if(impl.entries, [&](Entry &entry) {
    bool gone = entry.closing && entry.loading.empty();
    if (gone) {
      impl.forget(entry);
    }
    return gone;
  });
  impl.set_goals();

  // Those that are furthest from their goal come first, one level at a time.
  std::vector<Entry *> behind;
  for (auto &entry : impl.entries) {
    if (entry.goal < entry.mapped && !entry.failed && !entry.closing) {
      behind.push_back(&entry);
    }
  }
  while (!behind.empty() && impl.in_flight < impl.options.in_flight) {
    auto next = std::ranges::max_element(behind, {}, [](const Entry *entry) {
      return entry->mapped - entry->goal;
    });
    auto &entry = **next;
    if (!impl.make_room(entry.sizes[entry.mapped - 1])) {
      break;
    }
    if (auto result = impl.start(entry); !result) {
      return result;
    }
    if (entry.goal == entry.mapped) {
      behind.erase(next);
    }
  }
  impl.start_reads();
  return {};
}

u32 TextureStreamer::level(Texture texture) const
{
  std::scoped_lock lock(impl_->mutex);
  return impl_->find(texture).shown;
}

TextureStreamerStats TextureStreamer::stats() const
{
  std::scoped_lock lock(impl_->mutex);
  TextureStreamerStats out{.used = impl_->used, .loaded = impl_->loaded};
  for (auto &entry : impl_->entries) {
    ++out.textures;
    out.loading += static_cast<u32>(entry.loading.size());
    out.waiting += entry.shown > entry.wanted;
    out.failed += entry.failed;
  }
  return out;
}

} // namespace dazzle
