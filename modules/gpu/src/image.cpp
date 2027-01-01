#include "state.hpp"
#include <dazzle/gpu/image.hpp>
#include <wincodec.h>

namespace dazzle {

namespace {

using detail::ComPtr;

// The imaging part of Windows needs COM on the calling thread.
class ComScope {
public:
  ComScope() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
  {
  }

  ~ComScope()
  {
    if (SUCCEEDED(result_)) {
      CoUninitialize();
    }
  }

  ComScope(const ComScope &) = delete;
  ComScope &operator=(const ComScope &) = delete;

private:
  HRESULT result_;
};

Result<ComPtr<IWICImagingFactory>> imaging()
{
  ComPtr<IWICImagingFactory> factory;
  auto made = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
  if (auto result = detail::check(made); !result) {
    return fail(result.error());
  }
  return factory;
}

Result<Image> decode(IWICImagingFactory &factory, IWICBitmapDecoder &decoder)
{
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> converter;
  auto result = decoder.GetFrame(0, &frame);
  if (SUCCEEDED(result)) {
    result = factory.CreateFormatConverter(&converter);
  }
  if (SUCCEEDED(result)) {
    result = converter->Initialize(
      frame.Get(),
      GUID_WICPixelFormat32bppRGBA,
      WICBitmapDitherTypeNone,
      nullptr,
      0,
      WICBitmapPaletteTypeCustom);
  }
  Image image;
  if (SUCCEEDED(result)) {
    result = converter->GetSize(&image.width, &image.height);
  }
  if (SUCCEEDED(result)) {
    auto size = static_cast<u64>(image.width) * image.height * 4;
    if (size > UINT_MAX) {
      return fail(Errc::invalid_argument);
    }
    image.pixels.resize(size);
    auto *bytes = reinterpret_cast<BYTE *>(image.pixels.data());
    result = converter->CopyPixels(nullptr, image.width * 4, static_cast<UINT>(size), bytes);
  }
  if (auto done = detail::check(result); !done) {
    return fail(done.error());
  }
  return image;
}

} // namespace

Result<void> save_png(std::string_view path, std::span<const std::byte> pixels, u32 width, u32 height, Format format)
{
  bool blue_first = format == Format::bgra8_srgb || format == Format::bgra8_unorm;
  bool known = blue_first || format == Format::rgba8_srgb || format == Format::rgba8_unorm;
  auto count = static_cast<std::size_t>(width) * height;
  if (!known || !count || pixels.size() < count * 4) {
    return fail(Errc::invalid_argument);
  }
  std::vector<BYTE> rows(count * 3);
  for (std::size_t i = 0; i < count; ++i) {
    for (std::size_t channel = 0; channel < 3; ++channel) {
      auto from = blue_first ? channel : 2 - channel;
      rows[i * 3 + channel] = static_cast<BYTE>(pixels[i * 4 + from]);
    }
  }
  ComScope com;
  auto factory = imaging();
  if (!factory) {
    return fail(factory.error());
  }
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  auto pixel_format = GUID_WICPixelFormat24bppBGR;
  auto result = (*factory)->CreateStream(&stream);
  if (SUCCEEDED(result)) {
    result = stream->InitializeFromFilename(detail::wide(path).c_str(), GENERIC_WRITE);
  }
  if (SUCCEEDED(result)) {
    result = (*factory)->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  }
  if (SUCCEEDED(result)) {
    result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  }
  if (SUCCEEDED(result)) {
    result = encoder->CreateNewFrame(&frame, nullptr);
  }
  if (SUCCEEDED(result)) {
    result = frame->Initialize(nullptr);
  }
  if (SUCCEEDED(result)) {
    result = frame->SetSize(width, height);
  }
  if (SUCCEEDED(result)) {
    result = frame->SetPixelFormat(&pixel_format);
  }
  if (SUCCEEDED(result)) {
    result = frame->WritePixels(height, width * 3, static_cast<UINT>(rows.size()), rows.data());
  }
  if (SUCCEEDED(result)) {
    result = frame->Commit();
  }
  if (SUCCEEDED(result)) {
    result = encoder->Commit();
  }
  return detail::check(result);
}

Result<Image> load_image(std::string_view path)
{
  ComScope com;
  auto factory = imaging();
  if (!factory) {
    return fail(factory.error());
  }
  ComPtr<IWICBitmapDecoder> decoder;
  auto opened = (*factory)->CreateDecoderFromFilename(
    detail::wide(path).c_str(),
    nullptr,
    GENERIC_READ,
    WICDecodeMetadataCacheOnDemand,
    &decoder);
  if (auto result = detail::check(opened); !result) {
    return fail(result.error());
  }
  return decode(*factory->Get(), *decoder.Get());
}

Result<Image> load_image(std::span<const std::byte> file)
{
  ComScope com;
  auto factory = imaging();
  if (!factory) {
    return fail(factory.error());
  }
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  auto result = (*factory)->CreateStream(&stream);
  if (SUCCEEDED(result)) {
    // The stream only reads, although its interface does not say so.
    auto *bytes = reinterpret_cast<BYTE *>(const_cast<std::byte *>(file.data()));
    result = stream->InitializeFromMemory(bytes, static_cast<DWORD>(file.size()));
  }
  if (SUCCEEDED(result)) {
    result = (*factory)->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
  }
  if (auto opened = detail::check(result); !opened) {
    return fail(opened.error());
  }
  return decode(*factory->Get(), *decoder.Get());
}

} // namespace dazzle
