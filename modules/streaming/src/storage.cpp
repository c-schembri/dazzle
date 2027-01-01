#include <dazzle/streaming/storage.hpp>
#include <windows.h>
#include <d3d12.h>
#include <dstorage.h>
#include <dstorageerr.h>
#include <wrl/client.h>
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/log.hpp>
#include <algorithm>
#include <filesystem>
#include <format>
#include <map>

namespace dazzle {

using detail::require;
using Microsoft::WRL::ComPtr;

namespace {

/// Results that are remembered at once.
constexpr u32 status_count = 1024;

Error error_of(HRESULT result)
{
  switch (result) {
  case DXGI_ERROR_DEVICE_REMOVED:
  case DXGI_ERROR_DEVICE_HUNG:
  case DXGI_ERROR_DEVICE_RESET:
    return make_error_code(Errc::device_lost);
  case E_OUTOFMEMORY:
    return make_error_code(Errc::out_of_memory);
  case HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND):
  case HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND):
    return make_error_code(Errc::not_found);
  default:
    return make_error_code(Errc::io_error);
  }
}

Result<void> check(HRESULT result, std::string_view what)
{
  if (SUCCEEDED(result)) {
    return {};
  }
  log(LogLevel::error, std::format("{} failed (0x{:08x})", what, static_cast<u32>(result)));
  return fail(error_of(result));
}

DSTORAGE_COMPRESSION_FORMAT native_compression(Compression compression)
{
  return compression == Compression::gdeflate ? DSTORAGE_COMPRESSION_FORMAT_GDEFLATE : DSTORAGE_COMPRESSION_FORMAT_NONE;
}

} // namespace

struct Storage::Impl {
  Device &device;
  StorageOptions options;
  ComPtr<IDStorageFactory> factory;
  ComPtr<IDStorageQueue> queue;
  ComPtr<IDStorageStatusArray> statuses;
  detail::Pool<ComPtr<IDStorageFile>, StorageFileTag> files;
  std::mutex mutex;
  u64 last = 0;
  /// Errors of tickets whose place among the statuses was taken by later ones.
  std::map<u64, Error> old_errors;

  explicit Impl(Device &device, const StorageOptions &options) : device(device), options(options)
  {
  }

  ~Impl()
  {
    if (queue && last) {
      (void)wait(last);
    }
  }

  DSTORAGE_REQUEST request_for(const FileRange &from) const;
  void add(const DSTORAGE_REQUEST &request);
  std::optional<Result<void>> finished(u64 ticket);
  Result<void> wait(u64 ticket);
};

DSTORAGE_REQUEST Storage::Impl::request_for(const FileRange &from) const
{
  auto *file = files.find(from.file);
  require(file, "This file was closed or never opened");
  bool packed = from.compression != Compression::none;
  auto raw = packed ? from.raw_size : from.size;
  require(from.size && raw, "A read needs a size");
  require(from.size <= options.staging_size && raw <= options.staging_size, "A read is larger than the staging memory");
  DSTORAGE_REQUEST request{};
  request.Options.CompressionFormat = native_compression(from.compression);
  request.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
  request.Source.File = {file->Get(), from.offset, from.size};
  request.UncompressedSize = packed ? from.raw_size : 0;
  return request;
}

void Storage::Impl::add(const DSTORAGE_REQUEST &request)
{
  std::scoped_lock lock(mutex);
  queue->EnqueueRequest(&request);
}

std::optional<Result<void>> Storage::Impl::finished(u64 ticket)
{
  require(ticket && ticket <= last, "No submit() returned this ticket");
  if (ticket + status_count <= last) {
    auto found = old_errors.find(ticket);
    return found == old_errors.end() ? Result<void>{} : Result<void>{fail(found->second)};
  }
  auto place = static_cast<u32>(ticket % status_count);
  if (!statuses->IsComplete(place)) {
    return std::nullopt;
  }
  auto result = statuses->GetHResult(place);
  return SUCCEEDED(result) ? Result<void>{} : Result<void>{fail(error_of(result))};
}

Result<void> Storage::Impl::wait(u64 ticket)
{
  for (;;) {
    if (auto result = finished(ticket)) {
      return *result;
    }
    if (device.lost()) {
      return fail(Errc::device_lost);
    }
    Sleep(1);
  }
}

Result<Storage> Storage::create(Device &device, const StorageOptions &options)
{
  if (options.staging_size < 1u << 20) {
    return fail(Errc::invalid_argument);
  }
  // Fails once DirectStorage is running, which the documentation of the option tells. By default it would send
  // telemetry to Microsoft, which is not for a library to decide.
  DSTORAGE_CONFIGURATION1 configuration{
    .DisableTelemetry = TRUE,
    .DisableGpuDecompression = !options.unpack_on_gpu,
  };
  (void)DStorageSetConfiguration1(&configuration);
  auto impl = std::make_unique<Impl>(device, options);
  auto made = check(DStorageGetFactory(IID_PPV_ARGS(&impl->factory)), "Opening DirectStorage");
  if (!made) {
    return fail(made.error());
  }
  impl->factory->SetStagingBufferSize(options.staging_size);
  DSTORAGE_QUEUE_DESC desc{
    .SourceType = DSTORAGE_REQUEST_SOURCE_FILE,
    .Capacity = DSTORAGE_MAX_QUEUE_CAPACITY,
    .Priority = DSTORAGE_PRIORITY_NORMAL,
    .Name = "Dazzle",
    .Device = static_cast<ID3D12Device *>(device.native_device()),
  };
  made = check(impl->factory->CreateQueue(&desc, IID_PPV_ARGS(&impl->queue)), "Making a DirectStorage queue");
  if (made) {
    auto array = impl->factory->CreateStatusArray(status_count, "Dazzle", IID_PPV_ARGS(&impl->statuses));
    made = check(array, "Making a DirectStorage status array");
  }
  if (!made) {
    return fail(made.error());
  }
  return Storage(std::move(impl));
}

Storage::Storage(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

Storage::~Storage() = default;
Storage::Storage(Storage &&) noexcept = default;
Storage &Storage::operator=(Storage &&) noexcept = default;

Result<StorageFile> Storage::open(std::string_view path)
{
  std::filesystem::path native(std::u8string(path.begin(), path.end()));
  ComPtr<IDStorageFile> file;
  auto opened = impl_->factory->OpenFile(native.c_str(), IID_PPV_ARGS(&file));
  if (FAILED(opened)) {
    return fail(error_of(opened));
  }
  auto handle = impl_->files.add(std::move(file));
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  return handle;
}

void Storage::close(StorageFile file)
{
  ComPtr<IDStorageFile> old;
  if (impl_->files.remove(file, old)) {
    old->Close();
  }
}

void Storage::read(const FileRange &from, Buffer to, u64 offset)
{
  auto request = impl_->request_for(from);
  auto size = from.compression == Compression::none ? from.size : from.raw_size;
  require(offset + size <= impl_->device.description(to).size, "A read reaches beyond its buffer");
  request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
  request.Destination.Buffer = {static_cast<ID3D12Resource *>(impl_->device.native_resource(to)), offset, size};
  impl_->add(request);
}

void Storage::read(const FileRange &from, Texture to, const TextureRegion &region)
{
  auto request = impl_->request_for(from);
  auto desc = impl_->device.description(to);
  require(region.mip < desc.mips && region.layer < desc.layers, "This mip level or layer does not exist");
  auto rest = [&](u32 wanted, u32 size, u32 begin) {
    return begin + (wanted ? wanted : std::max(1u, size >> region.mip) - begin);
  };
  auto block = format_info(desc.format).block;
  auto round = [&](u32 size) {
    return (size + block - 1) / block * block;
  };
  request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_TEXTURE_REGION;
  request.Destination.Texture = {
    static_cast<ID3D12Resource *>(impl_->device.native_resource(to)),
    region.mip + region.layer * desc.mips,
    {
      region.x,
      region.y,
      region.z,
      round(rest(region.width, desc.width, region.x)),
      round(rest(region.height, desc.height, region.y)),
      rest(region.depth, desc.depth, region.z),
    },
  };
  impl_->add(request);
}

void Storage::read(const FileRange &from, std::span<std::byte> to)
{
  auto request = impl_->request_for(from);
  auto size = from.compression == Compression::none ? from.size : from.raw_size;
  require(to.size() == size, "A read into memory must fill it exactly");
  request.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_MEMORY;
  request.Destination.Memory = {to.data(), size};
  impl_->add(request);
}

u64 Storage::submit()
{
  auto &impl = *impl_;
  std::scoped_lock lock(impl.mutex);
  auto ticket = impl.last + 1;
  if (ticket > status_count) {
    auto old = ticket - status_count;
    if (auto result = impl.wait(old); !result) {
      impl.old_errors.emplace(old, result.error());
    }
  }
  impl.last = ticket;
  impl.queue->EnqueueStatus(impl.statuses.Get(), static_cast<u32>(ticket % status_count));
  impl.queue->Submit();
  return ticket;
}

std::optional<Result<void>> Storage::finished(u64 ticket)
{
  std::scoped_lock lock(impl_->mutex);
  return impl_->finished(ticket);
}

Result<void> Storage::wait(u64 ticket)
{
  for (;;) {
    if (auto result = finished(ticket)) {
      return *result;
    }
    if (impl_->device.lost()) {
      return fail(Errc::device_lost);
    }
    Sleep(1);
  }
}

namespace {

Result<ComPtr<IDStorageCompressionCodec>> open_codec()
{
  ComPtr<IDStorageCompressionCodec> codec;
  auto made = check(
    DStorageCreateCompressionCodec(DSTORAGE_COMPRESSION_FORMAT_GDEFLATE, 1, IID_PPV_ARGS(&codec)),
    "Opening the GDeflate codec");
  if (!made) {
    return fail(made.error());
  }
  return codec;
}

} // namespace

Result<std::vector<std::byte>> squeeze(std::span<const std::byte> data)
{
  auto codec = open_codec();
  if (!codec) {
    return fail(codec.error());
  }
  std::vector<std::byte> out((*codec)->CompressBufferBound(data.size()));
  size_t size = 0;
  auto packed = check(
    (*codec)->CompressBuffer(data.data(), data.size(), DSTORAGE_COMPRESSION_BEST_RATIO, out.data(), out.size(), &size),
    "Packing with GDeflate");
  if (!packed) {
    return fail(packed.error());
  }
  out.resize(size);
  return out;
}

Result<std::vector<std::byte>> unsqueeze(std::span<const std::byte> data, u32 raw_size)
{
  auto codec = open_codec();
  if (!codec) {
    return fail(codec.error());
  }
  std::vector<std::byte> out(raw_size);
  size_t size = 0;
  auto result = (*codec)->DecompressBuffer(data.data(), data.size(), out.data(), out.size(), &size);
  if (FAILED(result) || size != raw_size) {
    return fail(Errc::io_error);
  }
  return out;
}

} // namespace dazzle
