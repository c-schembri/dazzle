#include <dazzle/latency.hpp>
#include <dazzle/log.hpp>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
// These need the headers above.
#include <ffx_antilag2_dx12.h>
#include <nvapi.h>
#include <nvapi_interface.h>
#include <iterator>
#include <string_view>

namespace dazzle {

namespace {

namespace anti_lag = AMD::AntiLag2DX12;

/// Where the swap chain of FSR looks for Anti-Lag 2, to tell it which pictures were drawn and which were made up.
constexpr GUID anti_lag_data_id{0x5083ae5b, 0x8070, 0x4fca, {0x8e, 0xe5, 0x35, 0x82, 0xdd, 0x36, 0x7d, 0x13}};

struct AntiLagData {
  anti_lag::Context *context;
  bool enabled;
};

/// The few functions of NVAPI that Reflex needs. They come from the driver, so programs start without one.
struct Reflex {
  using Initialize = NvAPI_Status(__cdecl *)();
  using SetSleepMode = NvAPI_Status(__cdecl *)(IUnknown *, NV_SET_SLEEP_MODE_PARAMS *);
  using Sleep = NvAPI_Status(__cdecl *)(IUnknown *);
  using SetMarker = NvAPI_Status(__cdecl *)(IUnknown *, NV_LATENCY_MARKER_PARAMS *);

  Initialize unload = nullptr;
  SetSleepMode set_sleep_mode = nullptr;
  Sleep sleep = nullptr;
  SetMarker set_marker = nullptr;

  bool load()
  {
    auto *library = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
      return false;
    }
    using Query = void *(__cdecl *)(NvU32);
    auto query = reinterpret_cast<Query>(GetProcAddress(library, "nvapi_QueryInterface"));
    if (!query) {
      return false;
    }
    auto find = [&]<class F>(F &function, std::string_view name) {
      for (auto &entry : nvapi_interface_table) {
        if (entry.func == name) {
          function = reinterpret_cast<F>(query(entry.id));
          return function != nullptr;
        }
      }
      return false;
    };
    Initialize initialize = nullptr;
    bool complete = find(initialize, "NvAPI_Initialize") && find(unload, "NvAPI_Unload") &&
      find(set_sleep_mode, "NvAPI_D3D_SetSleepMode") && find(sleep, "NvAPI_D3D_Sleep") &&
      find(set_marker, "NvAPI_D3D_SetLatencyMarker");
    return complete && initialize() == NVAPI_OK;
  }
};

} // namespace

struct LatencyReducer::Impl {
  ID3D12Device *device;
  LatencyOptions options;
  LatencyMethod method = LatencyMethod::none;
  anti_lag::Context radeon;
  Reflex reflex;
  IDXGISwapChain4 *chain = nullptr;
  u64 frame = 0;
  bool simulated = false;

  Impl(Device &device, const LatencyOptions &options)
      : device(static_cast<ID3D12Device *>(device.native_device())), options(options)
  {
  }

  ~Impl();
  void apply();
  void mark(NV_LATENCY_MARKER_TYPE type);
};

LatencyReducer::Impl::~Impl()
{
  if (method == LatencyMethod::anti_lag) {
    anti_lag::DeInitialize(&radeon);
  } else if (method == LatencyMethod::reflex) {
    options = {.enabled = false};
    apply();
    reflex.unload();
  }
}

void LatencyReducer::Impl::apply()
{
  if (method != LatencyMethod::reflex) {
    // Anti-Lag 2 takes its options with every wait.
    return;
  }
  NV_SET_SLEEP_MODE_PARAMS params{};
  params.version = NV_SET_SLEEP_MODE_PARAMS_VER;
  params.bLowLatencyMode = options.enabled;
  params.bLowLatencyBoost = options.enabled && options.boost;
  params.minimumIntervalUs = options.maximum_fps ? 1'000'000 / options.maximum_fps : 0;
  params.bUseMarkersToOptimize = options.enabled;
  if (reflex.set_sleep_mode(device, &params) != NVAPI_OK) {
    method = LatencyMethod::none;
  }
}

void LatencyReducer::Impl::mark(NV_LATENCY_MARKER_TYPE type)
{
  NV_LATENCY_MARKER_PARAMS params{};
  params.version = NV_LATENCY_MARKER_PARAMS_VER;
  params.frameID = frame;
  params.markerType = type;
  reflex.set_marker(device, &params);
}

LatencyReducer::LatencyReducer(Device &device, const LatencyOptions &options)
    : impl_(std::make_unique<Impl>(device, options))
{
  auto &impl = *impl_;
  if (anti_lag::Initialize(&impl.radeon, impl.device) == S_OK) {
    impl.method = LatencyMethod::anti_lag;
  } else if (impl.reflex.load()) {
    impl.method = LatencyMethod::reflex;
    // Turns the method off if this card has none.
    impl.apply();
    if (impl.method == LatencyMethod::none) {
      impl.reflex.unload();
    }
  }
}

LatencyReducer::~LatencyReducer() = default;
LatencyReducer::LatencyReducer(LatencyReducer &&) noexcept = default;
LatencyReducer &LatencyReducer::operator=(LatencyReducer &&) noexcept = default;

LatencyMethod LatencyReducer::method() const noexcept
{
  return impl_->method;
}

void LatencyReducer::configure(const LatencyOptions &options)
{
  impl_->options = options;
  impl_->apply();
}

void LatencyReducer::wait()
{
  auto &impl = *impl_;
  ++impl.frame;
  impl.simulated = false;
  if (impl.method == LatencyMethod::anti_lag) {
    anti_lag::Update(&impl.radeon, impl.options.enabled, impl.options.maximum_fps);
  } else if (impl.method == LatencyMethod::reflex) {
    impl.reflex.sleep(impl.device);
    impl.mark(SIMULATION_START);
    impl.mark(INPUT_SAMPLE);
  }
}

void LatencyReducer::simulated()
{
  auto &impl = *impl_;
  if (impl.simulated) {
    return;
  }
  impl.simulated = true;
  if (impl.method == LatencyMethod::reflex) {
    impl.mark(SIMULATION_END);
    impl.mark(RENDERSUBMIT_START);
  }
}

PresentHook LatencyReducer::hook() noexcept
{
  return {
    .opened = [](void *context, void **swapchain, void *) -> Result<void> {
      static_cast<Impl *>(context)->chain = static_cast<IDXGISwapChain4 *>(*swapchain);
      return {};
    },
    .closing =
      [](void *context) {
        static_cast<Impl *>(context)->chain = nullptr;
      },
    .before =
      [](void *context) {
        auto &impl = *static_cast<Impl *>(context);
        if (impl.method == LatencyMethod::anti_lag) {
          AntiLagData data{&impl.radeon, impl.options.enabled};
          impl.chain->SetPrivateData(anti_lag_data_id, sizeof(data), &data);
          anti_lag::MarkEndOfFrameRendering(&impl.radeon);
        } else if (impl.method == LatencyMethod::reflex) {
          if (!impl.simulated) {
            impl.simulated = true;
            impl.mark(SIMULATION_END);
            impl.mark(RENDERSUBMIT_START);
          }
          impl.mark(RENDERSUBMIT_END);
          impl.mark(PRESENT_START);
        }
      },
    .after =
      [](void *context) {
        auto &impl = *static_cast<Impl *>(context);
        if (impl.method == LatencyMethod::reflex) {
          impl.mark(PRESENT_END);
        }
      },
    .context = impl_.get(),
  };
}

} // namespace dazzle
