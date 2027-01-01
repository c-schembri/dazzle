#include "library.hpp"
#include <dazzle/fsr.hpp>
#include <limits>

namespace dazzle {

struct FsrFrameGenerator::Impl {
  Device &device;
  const detail::FsrLibrary &library;
  FsrFrameGeneratorOptions options;
  /// The swap chain of FSR, which makes the pictures and shows them at the right time.
  ffxContext presenter = nullptr;
  IDXGISwapChain4 *chain = nullptr;
  ffxContext context = nullptr;
  detail::FsrRetired retired;
  std::string version;
  Texture overlay;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  u32 width = 0;
  u32 height = 0;
  u64 frame = 0;
  /// The frame that is being recorded has what it takes.
  bool prepared = false;
  /// What the swap chain was told last.
  bool running = false;
  bool active = false;
  bool failed = false;
  bool has_overlay = false;

  Impl(Device &device, const detail::FsrLibrary &library, const FsrFrameGeneratorOptions &options)
      : device(device), library(library), options(options)
  {
  }

  ~Impl()
  {
    detail::require(!presenter, "The Swapchain must go before its FsrFrameGenerator");
    (void)device.wait_idle();
    retired.add(context);
    retired.clear(library);
  }

  Result<void> opened(void **swapchain, void *queue);
  bool open(u32 next_width, u32 next_height, DXGI_FORMAT next_format);
  bool configure(bool enabled);
  void record(ComputePass &pass, const FrameInput &input);
  void before();
  void pausing();
  void closing();
};

Result<void> FsrFrameGenerator::Impl::opened(void **swapchain, void *queue)
{
  detail::require(!presenter, "An FsrFrameGenerator works for one Swapchain only");
  auto *wrapped = static_cast<IDXGISwapChain4 *>(*swapchain);
  ffxCreateContextDescFrameGenerationSwapChainVersionDX12 api{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12},
    .version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION,
  };
  ffxCreateContextDescFrameGenerationSwapChainWrapDX12 desc{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WRAP_DX12, .pNext = &api.header},
    .swapchain = &wrapped,
    .gameQueue = static_cast<ID3D12CommandQueue *>(queue),
  };
  bool made = detail::fsr_checked(library.create(&presenter, &desc.header, nullptr), "replace the swap chain");
  *swapchain = wrapped;
  if (!made) {
    presenter = nullptr;
    return fail(Errc::unsupported_feature);
  }
  chain = wrapped;
  return {};
}

bool FsrFrameGenerator::Impl::open(u32 next_width, u32 next_height, DXGI_FORMAT next_format)
{
  if (width == next_width && height == next_height && format == next_format) {
    return !failed;
  }
  if (context) {
    configure(false);
    retired.add(std::exchange(context, nullptr));
  }
  width = next_width;
  height = next_height;
  format = next_format;
  ffxCreateContextDescFrameGenerationVersion api{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION},
    .version = FFX_FRAMEGENERATION_VERSION,
  };
  ffxCreateBackendDX12Desc backend{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, .pNext = &api.header},
    .device = static_cast<ID3D12Device *>(device.native_device()),
  };
  u32 flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED | FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE;
  if (format != DXGI_FORMAT_R8G8B8A8_UNORM) {
    flags |= FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE;
  }
  if (options.async_compute) {
    flags |= FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT;
  }
  ffxCreateContextDescFrameGeneration desc{
    .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, .pNext = &backend.header},
    .flags = flags,
    .displaySize = {width, height},
    .maxRenderSize = {width, height},
    .backBufferFormat = ffxApiGetSurfaceFormatDX12(format),
  };
  failed = !detail::fsr_checked(library.create(&context, &desc.header, nullptr), "start the frame generator");
  if (!failed) {
    version = library.version(context);
  }
  return !failed;
}

bool FsrFrameGenerator::Impl::configure(bool enabled)
{
  ffxConfigureDescFrameGeneration desc{};
  desc.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
  desc.swapChain = chain;
  if (enabled) {
    desc.frameGenerationCallback = [](ffxDispatchDescFrameGeneration *params, void *user) {
      auto &impl = *static_cast<Impl *>(user);
      return impl.library.dispatch(&impl.context, &params->header);
    };
    desc.frameGenerationCallbackUserContext = this;
  }
  desc.frameGenerationEnabled = enabled;
  desc.allowAsyncWorkloads = enabled && options.async_compute;
  desc.generationRect = {0, 0, static_cast<i32>(width), static_cast<i32>(height)};
  desc.frameID = frame;
  running = enabled;
  return detail::fsr_checked(library.configure(&context, &desc.header), "set up the frame generator");
}

void FsrFrameGenerator::Impl::record(ComputePass &pass, const FrameInput &input)
{
  retired.collect(library);
  auto *list = pass.native_list();
  if (!list || !chain || !options.enabled || prepared) {
    return;
  }
  DXGI_SWAP_CHAIN_DESC1 window{};
  bool whole = SUCCEEDED(chain->GetDesc1(&window)) && window.Width == input.output_width &&
    window.Height == input.output_height;
  if (!whole || !open(window.Width, window.Height, window.Format)) {
    return;
  }
  ++frame;
  if (!configure(true)) {
    failed = true;
    return;
  }
  ffxDispatchDescFrameGenerationPrepareV2 desc{};
  desc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
  desc.frameID = frame;
  desc.commandList = list;
  desc.renderSize = {input.width, input.height};
  desc.jitterOffset = {input.jitter.x, input.jitter.y};
  // From this picture to the last one.
  desc.motionVectorScale = {-static_cast<f32>(input.width), -static_cast<f32>(input.height)};
  desc.frameTimeDelta = input.seconds * 1000;
  desc.reset = input.reset;
  // The depth is reversed, and so are these.
  desc.cameraNear = std::numeric_limits<f32>::max();
  desc.cameraFar = input.near_distance;
  desc.cameraFovAngleVertical = input.field_of_view;
  desc.viewSpaceToMetersFactor = 1;
  desc.depth = detail::fsr_resource(device, input.depth);
  desc.motionVectors = detail::fsr_resource(device, input.motion);
  auto put = [](f32(&to)[3], Vec3 from) {
    to[0] = from.x;
    to[1] = from.y;
    to[2] = from.z;
  };
  put(desc.cameraPosition, input.position);
  put(desc.cameraRight, rotate(input.rotation, {1, 0, 0}));
  put(desc.cameraUp, rotate(input.rotation, {0, 1, 0}));
  put(desc.cameraForward, rotate(input.rotation, {0, 0, -1}));
  prepared = detail::fsr_checked(library.dispatch(&context, &desc.header), "prepare a picture");
  failed = !prepared;
}

void FsrFrameGenerator::Impl::before()
{
  if (!prepared && running) {
    configure(false);
  }
  active = std::exchange(prepared, false);
  if (overlay || has_overlay) {
    ffxConfigureDescFrameGenerationSwapChainRegisterUiResourceDX12 desc{};
    desc.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_REGISTERUIRESOURCE_DX12;
    desc.uiResource = detail::fsr_resource(device, overlay);
    // It keeps a copy, so that the next frame can draw into the texture at once.
    desc.flags = FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_USE_PREMUL_ALPHA |
      FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_ENABLE_INTERNAL_UI_DOUBLE_BUFFERING;
    detail::fsr_checked(library.configure(&presenter, &desc.header), "set the overlay");
    has_overlay = static_cast<bool>(overlay);
  }
}

void FsrFrameGenerator::Impl::pausing()
{
  if (running) {
    configure(false);
  }
  ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 desc{
    .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12},
  };
  detail::fsr_checked(library.dispatch(&presenter, &desc.header), "finish the last pictures");
}

void FsrFrameGenerator::Impl::closing()
{
  if (!presenter) {
    return;
  }
  retired.add(std::exchange(context, nullptr));
  width = 0;
  height = 0;
  prepared = false;
  active = false;
  has_overlay = false;
  chain = nullptr;
  library.destroy(&presenter, nullptr);
  presenter = nullptr;
}

Result<FsrFrameGenerator> FsrFrameGenerator::create(Device &device, const FsrFrameGeneratorOptions &options)
{
  auto *library = detail::FsrLibrary::load();
  bool supported = library && library->supports(device, FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION) &&
    library->supports(device, FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WRAP_DX12);
  if (!supported) {
    return fail(Errc::unsupported_feature);
  }
  return FsrFrameGenerator(std::make_unique<Impl>(device, *library, options));
}

FsrFrameGenerator::FsrFrameGenerator(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

FsrFrameGenerator::~FsrFrameGenerator() = default;
FsrFrameGenerator::FsrFrameGenerator(FsrFrameGenerator &&) noexcept = default;
FsrFrameGenerator &FsrFrameGenerator::operator=(FsrFrameGenerator &&) noexcept = default;

FrameGenerator FsrFrameGenerator::hook() noexcept
{
  return {
    .record =
      [](void *context, ComputePass &pass, const FrameInput &input) {
        static_cast<Impl *>(context)->record(pass, input);
      },
    .context = impl_.get(),
  };
}

PresentHook FsrFrameGenerator::present_hook() noexcept
{
  return {
    .opened =
      [](void *context, void **swapchain, void *queue) {
        return static_cast<Impl *>(context)->opened(swapchain, queue);
      },
    .pausing =
      [](void *context) {
        static_cast<Impl *>(context)->pausing();
      },
    .closing =
      [](void *context) {
        static_cast<Impl *>(context)->closing();
      },
    .before =
      [](void *context) {
        static_cast<Impl *>(context)->before();
      },
    .overlay =
      [](void *context) {
        return static_cast<Impl *>(context)->overlay;
      },
    .context = impl_.get(),
  };
}

void FsrFrameGenerator::set_enabled(bool enabled) noexcept
{
  impl_->options.enabled = enabled;
}

void FsrFrameGenerator::set_overlay(Texture texture) noexcept
{
  impl_->overlay = texture;
}

bool FsrFrameGenerator::active() const noexcept
{
  return impl_->active;
}

const std::string &FsrFrameGenerator::version() const noexcept
{
  return impl_->version;
}

} // namespace dazzle
