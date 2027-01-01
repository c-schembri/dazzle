#include <dazzle/compress.hpp>
#include <bc7enc.h>
#include <rgbcx.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace dazzle {

namespace {

struct Kind {
  u32 block_size = 0;
  bool srgb = false;
  void (*encode)(void *block, const u8 *pixels) = nullptr;
};

void encode_bc7(void *block, const u8 *pixels)
{
  static const auto options = [] {
    bc7enc_compress_block_params out;
    bc7enc_compress_block_params_init(&out);
    return out;
  }();
  bc7enc_compress_block(block, pixels, &options);
}

void encode_bc1(void *block, const u8 *pixels)
{
  rgbcx::encode_bc1(10, block, pixels, true, false);
}

void encode_bc3(void *block, const u8 *pixels)
{
  rgbcx::encode_bc3(10, block, pixels);
}

void encode_bc4(void *block, const u8 *pixels)
{
  rgbcx::encode_bc4(block, pixels);
}

void encode_bc5(void *block, const u8 *pixels)
{
  rgbcx::encode_bc5(block, pixels);
}

Kind kind_of(Format format)
{
  switch (format) {
  case Format::bc1_unorm:
  case Format::bc1_srgb:
    return {8, format == Format::bc1_srgb, encode_bc1};
  case Format::bc3_unorm:
  case Format::bc3_srgb:
    return {16, format == Format::bc3_srgb, encode_bc3};
  case Format::bc4_unorm:
    return {8, false, encode_bc4};
  case Format::bc5_unorm:
    return {16, false, encode_bc5};
  case Format::bc7_unorm:
  case Format::bc7_srgb:
    return {16, format == Format::bc7_srgb, encode_bc7};
  default:
    return {};
  }
}

f32 to_light(u8 value)
{
  auto v = static_cast<f32>(value) / 255;
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

u8 from_light(f32 light)
{
  auto v = light <= 0.0031308f ? light * 12.92f : 1.055f * std::pow(light, 1 / 2.4f) - 0.055f;
  return static_cast<u8>(v * 255 + 0.5f);
}

using Pixels = std::vector<std::array<u8, 4>>;

/// The next smaller level. Every pixel covers two, or three where an odd size leaves one over.
Pixels halve(const Pixels &source, u32 width, u32 height, bool srgb)
{
  static const auto light = [] {
    std::array<f32, 256> out{};
    for (u32 i = 0; i < out.size(); ++i) {
      out[i] = to_light(static_cast<u8>(i));
    }
    return out;
  }();
  auto next_width = std::max(1u, width / 2);
  auto next_height = std::max(1u, height / 2);
  Pixels out(std::size_t{next_width} * next_height);
  for (u32 y = 0; y < next_height; ++y) {
    for (u32 x = 0; x < next_width; ++x) {
      auto right = x + 1 == next_width ? width : x * 2 + 2;
      auto bottom = y + 1 == next_height ? height : y * 2 + 2;
      std::array<f32, 4> sum{};
      f32 count = 0;
      for (auto j = y * 2; j < bottom; ++j) {
        for (auto i = x * 2; i < right; ++i) {
          auto &pixel = source[std::size_t{j} * width + i];
          for (u32 channel = 0; channel < 4; ++channel) {
            bool curved = srgb && channel < 3;
            sum[channel] += curved ? light[pixel[channel]] : static_cast<f32>(pixel[channel]);
          }
          ++count;
        }
      }
      auto &pixel = out[std::size_t{y} * next_width + x];
      for (u32 channel = 0; channel < 4; ++channel) {
        bool curved = srgb && channel < 3;
        auto average = sum[channel] / count;
        pixel[channel] = curved ? from_light(average) : static_cast<u8>(average + 0.5f);
      }
    }
  }
  return out;
}

void prepare_tables()
{
  [[maybe_unused]] static const bool ready = [] {
    bc7enc_compress_block_init();
    rgbcx::init();
    return true;
  }();
}

} // namespace

Result<CompressedImage> compress(const Image &image, const CompressOptions &options)
{
  auto kind = kind_of(options.format);
  auto size = std::size_t{image.width} * image.height;
  bool valid = kind.encode && size && image.width % 4 == 0 && image.height % 4 == 0 && image.pixels.size() == size * 4;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  prepare_tables();
  CompressedImage out{.format = options.format, .width = image.width, .height = image.height};
  Pixels pixels(size);
  std::memcpy(pixels.data(), image.pixels.data(), image.pixels.size());
  auto width = image.width;
  auto height = image.height;
  while (true) {
    auto columns = (width + 3) / 4;
    auto rows = (height + 3) / 4;
    auto &level = out.levels.emplace_back(std::size_t{columns} * rows * kind.block_size);
    auto encode_row = [&](u32 row) {
      for (u32 column = 0; column < columns; ++column) {
        // Small levels repeat their last pixels to fill a block.
        std::array<std::array<u8, 4>, 16> block;
        for (u32 i = 0; i < 16; ++i) {
          auto x = std::min(column * 4 + i % 4, width - 1);
          auto y = std::min(row * 4 + i / 4, height - 1);
          block[i] = pixels[std::size_t{y} * width + x];
        }
        kind.encode(level.data() + (std::size_t{row} * columns + column) * kind.block_size, block[0].data());
      }
    };
    parallel_for(options.workers, rows, encode_row);
    if (!options.mips || (width == 1 && height == 1)) {
      return out;
    }
    pixels = halve(pixels, width, height, kind.srgb);
    width = std::max(1u, width / 2);
    height = std::max(1u, height / 2);
  }
}

Result<Texture> create_texture(Device &device, const CompressedImage &image, std::string name)
{
  if (image.levels.empty()) {
    return fail(Errc::invalid_argument);
  }
  auto texture = device.create_texture({
    .format = image.format,
    .width = image.width,
    .height = image.height,
    .mips = static_cast<u32>(image.levels.size()),
    .name = std::move(name),
  });
  if (!texture) {
    return texture;
  }
  for (u32 i = 0; i < image.levels.size(); ++i) {
    if (auto filled = device.upload(*texture, image.levels[i], {.mip = i}); !filled) {
      device.destroy(*texture);
      return fail(filled.error());
    }
  }
  return texture;
}

} // namespace dazzle
