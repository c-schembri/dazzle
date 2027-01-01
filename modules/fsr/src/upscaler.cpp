#include "library.hpp"
#include <dazzle/fsr.hpp>
#include <algorithm>
#include <limits>

namespace dazzle {

struct FsrUpscaler::Impl {
  Device &device;
  const detail::FsrLibrary &library;
  FsrUpscalerOptions options;
  ffxContext context = nullptr;
  detail::FsrRetired retired;
  std::string version;
  u32 width = 0;
  u32 height = 0;
  bool finds_exposure = false;
  bool failed = false;

  Impl(Device &device, const detail::FsrLibrary &library, const FsrUpscalerOptions &options)
      : device(device), library(library), options(options)
  {
  }

  ~Impl()
  {
    (void)device.wait_idle();
    retired.add(context);
    retired.clear(library);
  }

  bool open(u32 next_width, u32 next_height, bool next_finds_exposure);
  void record(ComputePass &pass, const UpscaleInput &input);
};

bool FsrUpscaler::Impl::open(u32 next_width, u32 next_height, bool next_finds_exposure)
{
  if (width == next_width && height == next_height && finds_exposure == next_finds_exposure) {
    return !failed;
  }
  retired.add(std::exchange(context, nullptr));
  width = next_width;
  height = next_height;
  finds_exposure = next_finds_exposure;
  ffxCreateContextDescUpscaleVersion api{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION},
    .version = FFX_UPSCALER_VERSION,
  };
  ffxCreateBackendDX12Desc backend{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, .pNext = &api.header},
    .device = static_cast<ID3D12Device *>(device.native_device()),
  };
  u32 flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED |
    FFX_UPSCALE_ENABLE_DEPTH_INFINITE | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION;
  if (finds_exposure) {
    flags |= FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
  }
  ffxCreateContextDescUpscale desc{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, .pNext = &backend.header},
    .flags = flags,
    .maxRenderSize = {width, height},
    .maxUpscaleSize = {width, height},
    .fpMessage = detail::fsr_message,
  };
  failed = !detail::fsr_checked(library.create(&context, &desc.header, nullptr), "start the upscaler");
  if (!failed) {
    version = library.version(context);
  }
  return !failed;
}

void FsrUpscaler::Impl::record(ComputePass &pass, const UpscaleInput &input)
{
  retired.collect(library);
  auto *list = pass.native_list();
  if (!list || !open(input.output_width, input.output_height, input.exposure <= 0)) {
    return;
  }
  ffxDispatchDescUpscale desc{};
  desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
  desc.commandList = list;
  desc.color = detail::fsr_resource(device, input.light);
  desc.depth = detail::fsr_resource(device, input.depth);
  desc.motionVectors = detail::fsr_resource(device, input.motion);
  desc.output = detail::fsr_resource(device, input.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
  desc.jitterOffset = {input.jitter.x, input.jitter.y};
  // From this picture to the last one.
  desc.motionVectorScale = {-static_cast<f32>(input.width), -static_cast<f32>(input.height)};
  desc.renderSize = {input.width, input.height};
  desc.upscaleSize = {input.output_width, input.output_height};
  desc.enableSharpening = options.sharpness > 0;
  desc.sharpness = std::clamp(options.sharpness, 0.0f, 1.0f);
  desc.frameTimeDelta = input.seconds * 1000;
  // FSR divides by this. Its own guess makes thin bright things vanish from dark pictures.
  desc.preExposure = finds_exposure ? 1 : 1 / input.exposure;
  desc.reset = input.reset;
  // The depth is reversed, and so are these.
  desc.cameraNear = std::numeric_limits<f32>::max();
  desc.cameraFar = input.near_distance;
  desc.cameraFovAngleVertical = input.field_of_view;
  desc.viewSpaceToMetersFactor = 1;
  if (!detail::fsr_checked(library.dispatch(&context, &desc.header), "scale a picture")) {
    failed = true;
  }
}

Result<FsrUpscaler> FsrUpscaler::create(Device &device, const FsrUpscalerOptions &options)
{
  auto *library = detail::FsrLibrary::load();
  if (!library || !library->supports(device, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE)) {
    return fail(Errc::unsupported_feature);
  }
  return FsrUpscaler(std::make_unique<Impl>(device, *library, options));
}

FsrUpscaler::FsrUpscaler(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

FsrUpscaler::~FsrUpscaler() = default;
FsrUpscaler::FsrUpscaler(FsrUpscaler &&) noexcept = default;
FsrUpscaler &FsrUpscaler::operator=(FsrUpscaler &&) noexcept = default;

Upscaler FsrUpscaler::hook() noexcept
{
  return {
    .record =
      [](void *context, ComputePass &pass, const UpscaleInput &input) {
        static_cast<Impl *>(context)->record(pass, input);
      },
    .context = impl_.get(),
  };
}

void FsrUpscaler::set_sharpness(f32 sharpness) noexcept
{
  impl_->options.sharpness = sharpness;
}

const std::string &FsrUpscaler::version() const noexcept
{
  return impl_->version;
}

} // namespace dazzle
