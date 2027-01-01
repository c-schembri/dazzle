#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "support.hpp"
#include <dazzle/compress.hpp>
#include <cmath>

using namespace dazzle;
using namespace dazzle::test;

namespace {

using Color = std::array<f32, 4>;

/// Soft slopes in every channel.
Image slopes(u32 width, u32 height)
{
  Image out{.width = width, .height = height};
  for (u32 y = 0; y < height; ++y) {
    for (u32 x = 0; x < width; ++x) {
      auto across = x * 255 / (width - 1);
      auto down = y * 255 / (height - 1);
      for (auto value : {across, down, (across + down) / 2, 255 - across / 2}) {
        out.pixels.push_back(static_cast<std::byte>(value));
      }
    }
  }
  return out;
}

f32 to_light(f32 v)
{
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

} // namespace

TEST_CASE("the GPU reads back what was compressed")
{
  TestDevice device;
  auto read = device.compute("ReadCS");
  ThreadPool threads(3);
  auto image = slopes(64, 32);

  struct Kind {
    Format format;
    u32 channels;
    std::size_t bytes;
    f32 error;
  };

  const Kind kinds[] = {
    {Format::bc1_unorm, 3, 64 * 32 / 2, 0.02f},
    {Format::bc1_srgb, 3, 64 * 32 / 2, 0.02f},
    {Format::bc3_unorm, 4, 64 * 32, 0.02f},
    {Format::bc4_unorm, 1, 64 * 32 / 2, 0.01f},
    {Format::bc5_unorm, 2, 64 * 32, 0.01f},
    {Format::bc7_unorm, 4, 64 * 32, 0.015f},
    {Format::bc7_srgb, 4, 64 * 32, 0.015f},
  };
  for (auto &kind : kinds) {
    CAPTURE(static_cast<u32>(kind.format));
    auto alone = compress(image, {.format = kind.format});
    auto shared = compress(image, {.format = kind.format, .workers = threads.workers()});
    REQUIRE(alone);
    REQUIRE(shared);
    if (!alone || !shared) {
      continue;
    }
    CHECK(alone->levels == shared->levels);
    CHECK(alone->levels.size() == 7);
    CHECK(alone->levels[0].size() == kind.bytes);
    auto texture = create_texture(*device, *alone, "Slopes");
    REQUIRE(texture);
    if (!texture) {
      continue;
    }
    bool srgb = kind.format == Format::bc1_srgb || kind.format == Format::bc7_srgb;
    for (u32 level : {0u, 1u}) {
      CAPTURE(level);
      auto width = 64u >> level;
      auto height = 32u >> level;
      auto target = device->create_buffer({.size = width * height * 16, .stride = 16, .storage = true});
      REQUIRE(target);
      Readback readback;
      device.frame([&](Frame &frame) {
        {
          auto pass = frame.compute(
            {.name = "Read", .uses = {{*texture, Access::sampled}, {*target, Access::storage}}});
          pass.bind(read);
          pass.constants(std::array<u32, 4>{device->sampled(*texture), device->storage(*target), level, width});
          pass.dispatch(width, height);
        }
        readback = frame.read_back(*target);
      });
      auto pixels = device.read<Color>(readback);
      f64 error = 0;
      for (u32 i = 0; i < pixels.size(); ++i) {
        for (u32 channel = 0; channel < kind.channels; ++channel) {
          // A smaller level shows the average of its four pixels, which is the middle of a slope.
          f32 sum = 0;
          for (u32 j = 0; j < (1u << (level * 2)); ++j) {
            auto x = (i % width << level) + (j & 1);
            auto y = (i / width << level) + (j >> 1);
            auto value = static_cast<f32>(image.pixels[(y * 64 + x) * 4 + channel]) / 255;
            sum += srgb && channel < 3 ? to_light(value) : value;
          }
          error += std::abs(pixels[i][channel] - sum / static_cast<f32>(1u << (level * 2)));
        }
      }
      CHECK(error / static_cast<f64>(pixels.size() * kind.channels) < kind.error);
      device->destroy(*target);
    }
    device->destroy(*texture);
  }
}

TEST_CASE("the GPU reads back compressed light")
{
  TestDevice device;
  auto read = device.compute("ReadCS");
  ThreadPool threads(3);
  constexpr u32 side = 64;
  for (auto format : {Format::bc6h_unsigned_float, Format::bc6h_float}) {
    CAPTURE(static_cast<u32>(format));
    bool negative = format == Format::bc6h_float;
    // Slopes from a dark room to the sun.
    HdrImage image{.width = side, .height = side};
    for (u32 i = 0; i < side * side; ++i) {
      auto x = static_cast<f32>(i % side) / side;
      auto y = static_cast<f32>(i / side) / side;
      auto light = std::exp2(x * 16 - 4);
      image.pixels.push_back({light, light * (0.3f + 0.5f * y), negative ? -light : light * 0.1f});
    }
    auto alone = compress(image, {.format = format});
    auto shared = compress(image, {.format = format, .workers = threads.workers()});
    REQUIRE(alone);
    REQUIRE(shared);
    if (!alone || !shared) {
      return;
    }
    CHECK(alone->levels == shared->levels);
    CHECK(alone->levels.size() == 7);
    CHECK(alone->levels[0].size() == side * side);
    auto texture = create_texture(*device, *alone, "Light");
    REQUIRE(texture);
    if (!texture) {
      return;
    }
    for (u32 level : {0u, 1u}) {
      CAPTURE(level);
      auto width = side >> level;
      auto target = device->create_buffer({.size = width * width * 16, .stride = 16, .storage = true});
      REQUIRE(target);
      Readback readback;
      device.frame([&](Frame &frame) {
        {
          auto pass = frame.compute(
            {.name = "Read", .uses = {{*texture, Access::sampled}, {*target, Access::storage}}});
          pass.bind(read);
          pass.constants(std::array<u32, 4>{device->sampled(*texture), device->storage(*target), level, width});
          pass.dispatch(width, width);
        }
        readback = frame.read_back(*target);
      });
      auto pixels = device.read<Color>(readback);
      f64 error = 0;
      for (u32 i = 0; i < pixels.size(); ++i) {
        for (u32 channel = 0; channel < 3; ++channel) {
          f32 sum = 0;
          for (u32 j = 0; j < (1u << (level * 2)); ++j) {
            auto x = (i % width << level) + (j & 1);
            auto y = (i / width << level) + (j >> 1);
            sum += image.pixels[y * side + x][channel];
          }
          auto expected = sum / static_cast<f32>(1u << (level * 2));
          error += std::abs(pixels[i][channel] - expected) / std::abs(expected);
        }
      }
      // As a part of each number, however bright.
      CHECK(error / static_cast<f64>(pixels.size() * 3) < 0.04);
      device->destroy(*target);
    }
    device->destroy(*texture);
  }
}

TEST_CASE("light that no texture can hold is clamped")
{
  HdrImage image{.width = 4, .height = 4, .pixels = std::vector(16, std::array{1e9f, -5.0f, std::nanf("")})};
  HdrImage limits{.width = 4, .height = 4, .pixels = std::vector(16, std::array{65504.0f, 0.0f, 0.0f})};
  auto clamped = compress(image);
  auto expected = compress(limits);
  REQUIRE(clamped);
  REQUIRE(expected);
  if (clamped && expected) {
    CHECK(clamped->levels == expected->levels);
    CHECK(clamped->format == Format::bc6h_unsigned_float);
  }
  CHECK(compress(image, {.format = Format::bc7_srgb}).error() == Errc::invalid_argument);
  CHECK(compress(HdrImage{}).error() == Errc::invalid_argument);
  image.width = 8;
  CHECK(compress(image).error() == Errc::invalid_argument);
}

TEST_CASE("pictures that do not fit are refused")
{
  auto image = slopes(8, 8);
  CHECK(compress(image, {.format = Format::rgba8_srgb}).error() == Errc::invalid_argument);
  CHECK(compress(image, {.format = Format::bc6h_float}).error() == Errc::invalid_argument);
  CHECK(compress(slopes(6, 8)).error() == Errc::invalid_argument);
  image.pixels.pop_back();
  CHECK(compress(image).error() == Errc::invalid_argument);
  CHECK(compress(Image{}).error() == Errc::invalid_argument);

  auto single = compress(slopes(8, 4), {.mips = false});
  REQUIRE(single);
  if (single) {
    CHECK(single->levels.size() == 1);
  }
}
