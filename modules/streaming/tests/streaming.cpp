#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "support.hpp"
#include "texture_file.hpp"
#include <dazzle/streaming.hpp>
#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <random>
#include <thread>

using namespace dazzle;
using namespace dazzle::test;

namespace {

/// The CPU unpacks when rendering in software, so that both ways are tested and damaged data harms no driver.
bool on_gpu()
{
  return std::getenv("DAZZLE_TEST_SOFTWARE") == nullptr;
}

/// A file that goes away again.
class ScratchFile {
public:
  explicit ScratchFile(std::string_view name)
      : path_(
          (std::filesystem::temp_directory_path() /
            std::format("dazzle-{}-{}-{}", std::random_device{}(), on_gpu(), name))
            .string())
  {
  }

  ~ScratchFile()
  {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }

  ScratchFile(const ScratchFile &) = delete;
  ScratchFile &operator=(const ScratchFile &) = delete;

  const std::string &path() const
  {
    return path_;
  }

  void write(std::span<const std::byte> data) const
  {
    std::ofstream file(path_, std::ios::binary);
    file.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
  }

  std::vector<std::byte> read() const
  {
    std::vector<std::byte> out(std::filesystem::file_size(path_));
    std::ifstream file(path_, std::ios::binary);
    file.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size()));
    return out;
  }

private:
  std::string path_;
};

u32 texel(u32 seed, u32 mip, u32 x, u32 y)
{
  return (x / 3 * 7 + y * 13 + mip * 40 + seed * 91) & 0xffffff | 0xff000000;
}

std::vector<std::vector<std::byte>> levels_of(u32 width, u32 height, u32 seed)
{
  std::vector<std::vector<std::byte>> out;
  for (u32 mip = 0; (std::max(width, height) >> mip) > 0; ++mip) {
    auto w = std::max(width >> mip, 1u);
    auto h = std::max(height >> mip, 1u);
    std::vector<u32> texels(std::size_t{w} * h);
    for (u32 y = 0; y < h; ++y) {
      for (u32 x = 0; x < w; ++x) {
        texels[std::size_t{y} * w + x] = texel(seed, mip, x, y);
      }
    }
    auto bytes = std::as_bytes(std::span(texels));
    out.emplace_back(bytes.begin(), bytes.end());
  }
  return out;
}

/// Reads what a shader sees in a texture.
class Looker {
public:
  explicit Looker(TestDevice &device) : device_(device), pipeline_(device.compute("LookCS"))
  {
    auto made = device->create_buffer({.size = (1 + limit * limit) * 4, .stride = 4, .storage = true});
    REQUIRE(made);
    buffer_ = made.value_or(Buffer{});
  }

  /// Check that the finest level that shows is the right one, with every texel in its place.
  void look(Texture texture, u32 level, u32 width, u32 height, u32 seed)
  {
    Readback readback;
    device_.frame([&](Frame &frame) {
      {
        auto pass = frame.compute({.name = "Look", .uses = {{buffer_, Access::storage}}});
        pass.bind(pipeline_);
        pass.constants(std::array{device_->sampled(texture), device_->storage(buffer_), limit});
        pass.dispatch(limit / 8, limit / 8);
      }
      readback = frame.read_back(buffer_);
    });
    auto seen = device_.read<u32>(readback);
    width = std::max(width >> level, 1u);
    height = std::max(height >> level, 1u);
    CHECK(seen[0] == width);
    u32 wrong = 0;
    for (u32 y = 0; y < height; ++y) {
      for (u32 x = 0; x < width; ++x) {
        wrong += seen[1 + y * limit + x] != texel(seed, level, x, y);
      }
    }
    CHECK(wrong == 0);
  }

private:
  static constexpr u32 limit = 2048;
  TestDevice &device_;
  Pipeline pipeline_;
  Buffer buffer_;
};

Result<TextureStreamer> streamer(TestDevice &device, TextureStreamerOptions options = {})
{
  options.unpack_on_gpu = on_gpu();
  return TextureStreamer::create(*device, options);
}

/// Update until something holds or ten seconds are over.
template <class F>
bool update_until(TextureStreamer &streamer, F &&done)
{
  for (u32 i = 0; i < 5000; ++i) {
    CHECK(streamer.update());
    if (done()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}

} // namespace

TEST_CASE("packed data comes back the same")
{
  std::vector<u32> numbers(50'000);
  for (u32 i = 0; i < numbers.size(); ++i) {
    numbers[i] = i / 5;
  }
  auto raw = std::as_bytes(std::span(numbers));
  auto packed = squeeze(raw);
  REQUIRE(packed);
  CHECK(packed->size() < raw.size() / 2);
  auto back = unsqueeze(*packed, static_cast<u32>(raw.size()));
  REQUIRE(back);
  CHECK(std::ranges::equal(*back, raw));
  CHECK(!unsqueeze(*packed, static_cast<u32>(raw.size()) + 1));
}

TEST_CASE("files go straight into buffers, textures and memory")
{
  ScratchFile scratch("numbers");
  TestDevice device;
  auto storage = Storage::create(*device, {.unpack_on_gpu = on_gpu()});
  REQUIRE(storage);
  std::vector<u32> numbers(100'000);
  for (u32 i = 0; i < numbers.size(); ++i) {
    numbers[i] = i / 3 * 11;
  }
  auto raw = std::as_bytes(std::span(numbers));
  auto packed = squeeze(raw);
  REQUIRE(packed);
  std::vector<std::byte> content(raw.begin(), raw.end());
  content.insert(content.end(), packed->begin(), packed->end());
  scratch.write(content);

  CHECK(storage->open(scratch.path() + "-missing").error() == Errc::not_found);
  auto file = storage->open(scratch.path());
  REQUIRE(file);
  auto plain = device->create_buffer({.size = raw.size() + 256, .stride = 4});
  auto unpacked = device->create_buffer({.size = raw.size(), .stride = 4});
  auto picture = device->create_texture({.format = Format::rgba8_unorm, .width = 64, .height = 64});
  REQUIRE(plain);
  REQUIRE(unpacked);
  REQUIRE(picture);
  std::vector<std::byte> memory(raw.size());
  auto raw_size = static_cast<u32>(raw.size());
  FileRange squeezed{*file, raw.size(), static_cast<u32>(packed->size()), raw_size, Compression::gdeflate};
  storage->read({.file = *file, .size = raw_size}, *plain, 256);
  storage->read(squeezed, *unpacked);
  storage->read(squeezed, std::span(memory));
  // 16 rows of 64 texels, from the second row of numbers on.
  storage->read({.file = *file, .offset = 256, .size = 16 * 256}, *picture, {.y = 8, .height = 16});
  auto ticket = storage->submit();
  CHECK(storage->wait(ticket));
  CHECK(storage->finished(ticket).has_value());
  CHECK(std::ranges::equal(memory, raw));
  std::array<Readback, 3> readbacks;
  device.frame([&](Frame &frame) {
    readbacks = {frame.read_back(*plain), frame.read_back(*unpacked), frame.read_back(*picture)};
  });
  auto shifted = device.read<u32>(readbacks[0]);
  CHECK(std::ranges::equal(std::span(shifted).subspan(64), numbers));
  CHECK(device.read<u32>(readbacks[1]) == numbers);
  auto texels = device.read<u32>(readbacks[2]);
  CHECK(std::ranges::equal(std::span(texels).subspan(8 * 64, 16 * 64), std::span(numbers).subspan(64, 16 * 64)));

  // Reads beyond the end fail alone, and are still known after many others.
  storage->read({.file = *file, .offset = content.size() - 100, .size = 4096}, *plain);
  auto bad = storage->submit();
  CHECK(!storage->wait(bad));
  for (u32 i = 0; i < 1500; ++i) {
    storage->read({.file = *file, .size = 256}, *plain);
    ticket = storage->submit();
  }
  CHECK(storage->wait(ticket));
  auto known = storage->finished(bad);
  CHECK((known && !*known));
  storage->close(*file);
}

TEST_CASE("textures show more and more until they show what is wanted")
{
  std::array<ScratchFile, 2> files{ScratchFile("plain"), ScratchFile("squeezed")};
  TestDevice device;
  auto made = streamer(device, {.patience = 0});
  REQUIRE(made);
  if (!made) {
    return;
  }
  auto &textures = *made;
  Looker looker(device);
  for (bool squeezed : {false, true}) {
    CAPTURE(squeezed);
    auto levels = levels_of(1024, 2048, 1);
    auto &file = files[squeezed];
    TextureFileDesc desc{.format = Format::rgba8_unorm, .width = 1024, .height = 2048, .levels = levels};
    desc.squeeze = squeezed;
    REQUIRE(write_texture(file.path(), desc));
    auto texture = textures.open(file.path());
    REQUIRE(texture);
    if (!texture) {
      return;
    }
    auto smallest = textures.level(*texture);
    CHECK(smallest > 2);
    looker.look(*texture, smallest, 1024, 2048, 1);

    // Half of the full size, which the coarser levels precede.
    std::vector<u32> seen;
    CHECK(update_until(textures, [&] {
      textures.want(*texture, 1000);
      auto level = textures.level(*texture);
      if (seen.empty() || seen.back() != level) {
        seen.push_back(level);
        looker.look(*texture, level, 1024, 2048, 1);
      }
      return level == 1;
    }));
    CHECK(std::ranges::is_sorted(seen, std::greater{}));
    CHECK(update_until(textures, [&] {
      textures.want(*texture, 5000);
      return textures.level(*texture) == 0;
    }));
    looker.look(*texture, 0, 1024, 2048, 1);
    auto stats = textures.stats();
    CHECK(stats.textures == 1);
    CHECK(stats.failed == 0);
    CHECK(stats.used > 1024 * 2048 * 4);
    textures.close(*texture);
    CHECK(textures.update());
    CHECK(textures.stats().textures == 0);
    CHECK(textures.stats().used == 0);
  }
}

TEST_CASE("many textures share a budget, and what is wanted now goes first")
{
  std::deque<ScratchFile> files;
  TestDevice device;
  // About a quarter of what all levels take.
  constexpr u64 budget = 12u << 20;
  auto made = streamer(device, {.budget = budget, .in_flight = 4u << 20, .patience = 2});
  REQUIRE(made);
  if (!made) {
    return;
  }
  auto &textures = *made;
  Looker looker(device);
  std::vector<Texture> shared;
  for (u32 i = 0; i < 8; ++i) {
    auto levels = levels_of(1024, 1024, i);
    auto &file = files.emplace_back(std::format("shared{}", i));
    REQUIRE(write_texture(
      file.path(),
      {.format = Format::rgba8_unorm, .width = 1024, .height = 1024, .levels = levels, .squeeze = false}));
    shared.push_back(textures.open(file.path()).value_or(Texture{}));
    REQUIRE(shared.back());
  }
  u64 most = 0;
  auto settle = [&](auto &&want, auto &&done) {
    return update_until(textures, [&] {
      most = std::max(most, textures.stats().used);
      want();
      // Frames go on meanwhile, which memory that was dropped waits for.
      device.frame([](Frame &) {
      });
      return textures.stats().loading == 0 && done();
    });
  };
  // Two fit as a whole, and move on from texture to texture.
  for (u32 first = 0; first < 8; first += 2) {
    CAPTURE(first);
    CHECK(settle(
      [&] {
        textures.want(shared[first], 1024);
        textures.want(shared[first + 1], 1024);
      },
      [&] {
        return textures.level(shared[first]) == 0 && textures.level(shared[first + 1]) == 0;
      }));
    looker.look(shared[first], 0, 1024, 1024, first);
    looker.look(shared[first + 1], 0, 1024, 1024, first + 1);
  }
  // Nobody gets everything when all want it, but each gets its share.
  auto want_all = [&] {
    for (auto texture : shared) {
      textures.want(texture, 1024);
    }
  };
  CHECK(settle(want_all, [&] {
    return std::ranges::all_of(shared, [&](Texture texture) {
      return textures.level(texture) <= 1;
    });
  }));
  for (u32 i = 0; i < 8; ++i) {
    looker.look(shared[i], textures.level(shared[i]), 1024, 1024, i);
  }
  CHECK(most <= budget);
  CHECK(most > budget / 2);
}

TEST_CASE("textures open and close on other threads meanwhile")
{
  ScratchFile file("busy");
  TestDevice device;
  auto made = streamer(device, {.budget = 16u << 20});
  REQUIRE(made);
  if (!made) {
    return;
  }
  auto &textures = *made;
  auto levels = levels_of(512, 512, 5);
  REQUIRE(write_texture(file.path(), {.format = Format::rgba8_unorm, .width = 512, .height = 512, .levels = levels}));
  std::atomic<u32> running = 3;
  std::atomic<u32> failures = 0;
  std::vector<std::thread> threads;
  for (u32 i = 0; i < 3; ++i) {
    threads.emplace_back([&] {
      for (u32 j = 0; j < 20; ++j) {
        auto texture = textures.open(file.path());
        failures += !texture;
        if (texture) {
          for (u32 k = 0; k < j % 8; ++k) {
            textures.want(*texture, 512);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
          textures.close(*texture);
        }
      }
      --running;
    });
  }
  while (running) {
    CHECK(textures.update());
    device.frame([](Frame &) {
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }
  CHECK(failures == 0);
  CHECK(update_until(textures, [&] {
    return textures.stats().textures == 0;
  }));
}

TEST_CASE("files that are no textures are refused")
{
  ScratchFile file("damaged");
  TestDevice device;
  auto made = streamer(device);
  REQUIRE(made);
  if (!made) {
    return;
  }
  auto levels = levels_of(256, 128, 3);
  TextureFileDesc desc{.format = Format::rgba8_unorm, .width = 256, .height = 128, .levels = levels};
  CHECK(made->open(file.path()).error() == Errc::not_found);
  REQUIRE(write_texture(file.path(), desc));
  auto good = file.read();
  CHECK(detail::read_header(file.path()));
  // Any other number in the header or the list of parts makes no sense, except for the places of data and formats.
  auto header = 32 + detail::read_header(file.path())->chunks.size() * sizeof(detail::TextureChunk);
  u32 changed = 0;
  u32 accepted = 0;
  for (std::size_t i = 0; i < header; ++i) {
    for (auto value : {0x00, 0x01, 0x7f, 0xff}) {
      auto bad = good;
      bad[i] = static_cast<std::byte>(value);
      if (bad[i] != good[i]) {
        ++changed;
        file.write(bad);
        accepted += detail::read_header(file.path()).has_value();
      }
    }
  }
  CHECK(accepted < changed / 2);
  // The smallest levels are checked as a whole.
  auto spoiled = good;
  spoiled.back() ^= std::byte{1};
  file.write(spoiled);
  CHECK(made->open(file.path()).error() == Errc::io_error);
  for (std::size_t size : {std::size_t{0}, std::size_t{31}, header - 1, good.size() - 1}) {
    file.write(std::span(good).first(size));
    CHECK(made->open(file.path()).error() == Errc::io_error);
  }
  desc.width = 255;
  CHECK(write_texture(file.path(), desc).error() == Errc::invalid_argument);
}

TEST_CASE("a texture with damaged data keeps its smaller levels")
{
  if (on_gpu()) {
    return;
  }
  ScratchFile file("spoiled");
  TestDevice device;
  auto made = streamer(device);
  REQUIRE(made);
  if (!made) {
    return;
  }
  auto levels = levels_of(1024, 1024, 4);
  REQUIRE(write_texture(file.path(), {.format = Format::rgba8_unorm, .width = 1024, .height = 1024, .levels = levels}));
  auto content = file.read();
  auto header = detail::read_header(file.path());
  REQUIRE(header);
  CHECK(header->chunks[0].squeezed == 1);
  for (u32 i = 0; i < header->chunks[0].size; ++i) {
    content[header->chunks[0].offset + i] = std::byte{0xa5};
  }
  file.write(content);
  auto texture = made->open(file.path());
  REQUIRE(texture);
  CHECK(update_until(*made, [&] {
    made->want(*texture, 1024);
    return made->stats().failed == 1;
  }));
  CHECK(made->update());
  Looker looker(device);
  looker.look(*texture, 1, 1024, 1024, 4);
}
