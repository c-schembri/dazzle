#include <dazzle/compress.hpp>
#include <bc7enc.h>
#include <BC.h>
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

using Pixel = std::array<u8, 4>;
using Light = std::array<f32, 3>;

/// The largest number of a half float.
constexpr f32 brightest = 65504;

/// Goes over the next smaller level. Every pixel there covers two along each side, or three where an odd size leaves
/// one over. Gives each one and a list of those it covers.
template <class T, class Average>
std::vector<T> halve(const std::vector<T> &source, u32 width, u32 height, Average &&average)
{
  auto next_width = std::max(1u, width / 2);
  auto next_height = std::max(1u, height / 2);
  std::vector<T> out;
  out.reserve(std::size_t{next_width} * next_height);
  for (u32 y = 0; y < next_height; ++y) {
    for (u32 x = 0; x < next_width; ++x) {
      auto right = x + 1 == next_width ? width : x * 2 + 2;
      auto bottom = y + 1 == next_height ? height : y * 2 + 2;
      std::array<T, 9> covered;
      u32 count = 0;
      for (auto j = y * 2; j < bottom; ++j) {
        for (auto i = x * 2; i < right; ++i) {
          covered[count++] = source[std::size_t{j} * width + i];
        }
      }
      out.push_back(average(std::span<const T>(covered).first(count)));
    }
  }
  return out;
}

Pixel average_pixel(std::span<const Pixel> pixels, bool srgb)
{
  static const auto light = [] {
    std::array<f32, 256> out{};
    for (u32 i = 0; i < out.size(); ++i) {
      out[i] = to_light(static_cast<u8>(i));
    }
    return out;
  }();
  Pixel out;
  for (u32 channel = 0; channel < 4; ++channel) {
    bool curved = srgb && channel < 3;
    f32 sum = 0;
    for (auto &pixel : pixels) {
      sum += curved ? light[pixel[channel]] : static_cast<f32>(pixel[channel]);
    }
    auto average = sum / static_cast<f32>(pixels.size());
    out[channel] = curved ? from_light(average) : static_cast<u8>(average + 0.5f);
  }
  return out;
}

Light average_light(std::span<const Light> pixels)
{
  Light out{};
  for (auto &pixel : pixels) {
    for (u32 channel = 0; channel < 3; ++channel) {
      out[channel] += pixel[channel] / static_cast<f32>(pixels.size());
    }
  }
  return out;
}

/// Turn every level into blocks. encode gets a place for the block and 16 pixels.
template <class T, class Encode, class Average>
void compress_levels(
  CompressedImage &out,
  std::vector<T> pixels,
  u32 block_size,
  bool mips,
  const Workers &workers,
  Encode &&encode,
  Average &&average)
{
  auto width = out.width;
  auto height = out.height;
  while (true) {
    auto columns = (width + 3) / 4;
    auto rows = (height + 3) / 4;
    auto &level = out.levels.emplace_back(std::size_t{columns} * rows * block_size);
    auto encode_row = [&](u32 row) {
      for (u32 column = 0; column < columns; ++column) {
        // Small levels repeat their last pixels to fill a block.
        std::array<T, 16> block;
        for (u32 i = 0; i < 16; ++i) {
          auto x = std::min(column * 4 + i % 4, width - 1);
          auto y = std::min(row * 4 + i / 4, height - 1);
          block[i] = pixels[std::size_t{y} * width + x];
        }
        encode(level.data() + (std::size_t{row} * columns + column) * block_size, block);
      }
    };
    parallel_for(workers, rows, encode_row);
    if (!mips || (width == 1 && height == 1)) {
      return;
    }
    pixels = halve(pixels, width, height, average);
    width = std::max(1u, width / 2);
    height = std::max(1u, height / 2);
  }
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
  std::vector<Pixel> pixels(size);
  std::memcpy(pixels.data(), image.pixels.data(), image.pixels.size());
  compress_levels(
    out,
    std::move(pixels),
    kind.block_size,
    options.mips,
    options.workers,
    [&](void *block, const std::array<Pixel, 16> &source) {
      kind.encode(block, source[0].data());
    },
    [&](std::span<const Pixel> covered) {
      return average_pixel(covered, kind.srgb);
    });
  return out;
}

Result<CompressedImage> compress(const HdrImage &image, const HdrCompressOptions &options)
{
  bool negative = options.format == Format::bc6h_float;
  auto size = std::size_t{image.width} * image.height;
  bool valid = (negative || options.format == Format::bc6h_unsigned_float) && size && image.width % 4 == 0 &&
    image.height % 4 == 0 && image.pixels.size() == size;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  CompressedImage out{.format = options.format, .width = image.width, .height = image.height};
  auto pixels = image.pixels;
  for (auto &pixel : pixels) {
    for (auto &value : pixel) {
      value = std::isnan(value) ? 0 : std::clamp(value, negative ? -brightest : 0, brightest);
    }
  }
  auto encode = [&](void *block, const std::array<Light, 16> &source) {
    DirectX::XMVECTOR colors[16];
    for (u32 i = 0; i < 16; ++i) {
      colors[i] = DirectX::XMVectorSet(source[i][0], source[i][1], source[i][2], 1);
    }
    auto *bytes = static_cast<u8 *>(block);
    negative ? DirectX::D3DXEncodeBC6HS(bytes, colors, 0) : DirectX::D3DXEncodeBC6HU(bytes, colors, 0);
  };
  compress_levels(out, std::move(pixels), 16, options.mips, options.workers, encode, average_light);
  return out;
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
