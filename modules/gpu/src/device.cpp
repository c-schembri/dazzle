#include "state.hpp"
#include <algorithm>
#include <cctype>

namespace dazzle {

namespace detail {

namespace {

void __stdcall on_message(
  D3D12_MESSAGE_CATEGORY,
  D3D12_MESSAGE_SEVERITY severity,
  D3D12_MESSAGE_ID id,
  LPCSTR text,
  void *context)
{
  auto &device = *static_cast<DeviceState *>(context);
  if (severity == D3D12_MESSAGE_SEVERITY_ERROR || severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) {
    ++device.errors;
    log(LogLevel::error, text);
  } else if (severity == D3D12_MESSAGE_SEVERITY_WARNING) {
    log_format(LogLevel::warning, "{} [{}]", text, static_cast<u32>(id));
  }
}

std::string narrow(std::wstring_view text)
{
  auto length = static_cast<int>(text.size());
  auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
  std::string out(size, '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), size, nullptr, nullptr);
  return out;
}

std::string lower(std::string text)
{
  std::ranges::transform(text, text.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return text;
}

// Ask what the card can do. Newer runtimes want to know which version the question was written for.
template <class T>
HRESULT feature(ID3D12Device *device, D3D12_FEATURE name, T &data)
{
  ComPtr<ID3D12Device16> newest;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&newest)))) {
    return newest->CheckFeatureSupport1(name, &data, sizeof(data), D3D12_SDK_VERSION);
  }
  return device->CheckFeatureSupport(name, &data, sizeof(data));
}

// WARP that a program carries has to be loaded from a folder of its own. Without it, Windows uses its built-in one.
void load_software_renderer()
{
  std::wstring path(32768, L'\0');
  path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  path.resize(path.rfind(L'\\') + 1);
  path += L"WARP\\d3d10warp.dll";
  LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

u32 shader_model(ID3D12Device *device)
{
  // Old runtimes reject models that they do not know, so ask for less until one is accepted.
  for (u32 model : {0x69u, 0x68u, 0x67u, 0x66u}) {
    D3D12_FEATURE_DATA_SHADER_MODEL data{static_cast<D3D_SHADER_MODEL>(model)};
    if (SUCCEEDED(feature(device, D3D12_FEATURE_SHADER_MODEL, data))) {
      return data.HighestShaderModel;
    }
  }
  return 0;
}

bool usable(ID3D12Device *device)
{
  D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
  feature(device, D3D12_FEATURE_D3D12_OPTIONS, options);
  return shader_model(device) >= 0x66 && options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
}

} // namespace

std::wstring wide(std::string_view text)
{
  auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(size, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

Result<void> DeviceState::open()
{
  // Record enough to say which pass was running if the card stops responding.
  ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred)))) {
    dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  }
  UINT flags = 0;
  if (options.validation || options.gpu_validation) {
    ComPtr<ID3D12Debug1> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
      debug->SetEnableGPUBasedValidation(options.gpu_validation);
      flags = DXGI_CREATE_FACTORY_DEBUG;
    } else {
      log(
        LogLevel::warning,
        "Validation is not available: d3d12SDKLayers.dll is missing. dazzle_deploy(<target> DEBUG_LAYER) copies it");
    }
  }
  auto created = CreateDXGIFactory2(flags, IID_PPV_ARGS(&factory));
  if (FAILED(created) && flags) {
    // The debug layer of DXGI is an optional part of Windows.
    created = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
  }
  if (auto result = check(created); !result) {
    return result;
  }
  if (auto result = choose_adapter(); !result) {
    return result;
  }
  device->SetName(L"dazzle");
  if (SUCCEEDED(device.As(&messages))) {
    messages->RegisterMessageCallback(on_message, D3D12_MESSAGE_CALLBACK_FLAG_NONE, this, &message_cookie);
    D3D12_MESSAGE_ID quiet[] = {
      // Clearing to another colour than the one a texture was made for only costs a little speed.
      D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
      D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE,
      // Expected on the first run, before the cache knows a pipeline.
      D3D12_MESSAGE_ID_LOADPIPELINE_NAMENOTFOUND,
    };
    D3D12_INFO_QUEUE_FILTER filter{};
    filter.DenyList.NumIDs = static_cast<UINT>(std::size(quiet));
    filter.DenyList.pIDList = quiet;
    messages->AddStorageFilterEntries(&filter);
  }
  if (auto result = read_capabilities(); !result) {
    return result;
  }
  D3D12MA::ALLOCATOR_DESC memory{};
  memory.pDevice = device.Get();
  memory.pAdapter = adapter.Get();
  memory.Flags = static_cast<D3D12MA::ALLOCATOR_FLAGS>(
    D3D12MA::ALLOCATOR_FLAG_DEFAULT_POOLS_NOT_ZEROED | D3D12MA::ALLOCATOR_FLAG_MSAA_TEXTURES_ALWAYS_COMMITTED);
  if (auto result = check(D3D12MA::CreateAllocator(&memory, &allocator)); !result) {
    return result;
  }

  struct Entry {
    Queue &queue;
    D3D12_COMMAND_LIST_TYPE type;
    const wchar_t *name;
  };

  Entry entries[] = {
    {queues[graphics_queue], D3D12_COMMAND_LIST_TYPE_DIRECT, L"Graphics"},
    {queues[compute_queue], D3D12_COMMAND_LIST_TYPE_COMPUTE, L"Compute"},
    {uploader.queue, D3D12_COMMAND_LIST_TYPE_COPY, L"Copy"},
  };
  for (auto &entry : entries) {
    auto queue = create_queue(entry.type, entry.name);
    if (!queue) {
      return fail(queue.error());
    }
    entry.queue = std::move(*queue);
  }
  if (auto result = create_heaps(); !result) {
    return result;
  }
  if (auto result = create_root(); !result) {
    return result;
  }
  if (auto result = create_slots(); !result) {
    return result;
  }
  open_library();
  return {};
}

Result<void> DeviceState::choose_adapter()
{
  bool still_lost = false;
  auto try_adapter = [&](IDXGIAdapter4 *candidate) {
    ComPtr<ID3D12Device5> made;
    auto result = D3D12CreateDevice(candidate, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&made));
    // Direct3D has one device for each card, so a lost one that still exists is all it can offer.
    still_lost |= FAILED(result) && native_error(result) == Errc::device_lost;
    if (FAILED(result) || !usable(made.Get())) {
      return false;
    }
    adapter = candidate;
    device = std::move(made);
    return true;
  };
  ComPtr<IDXGIAdapter4> candidate;
  if (options.software) {
    load_software_renderer();
    if (SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&candidate))) && try_adapter(candidate.Get())) {
      return {};
    }
    return fail(still_lost ? Errc::device_lost : Errc::unsupported_gpu);
  }
  auto wanted = lower(options.adapter);
  for (UINT i = 0; factory->EnumAdapterByGpuPreference(
                     i,
                     DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                     IID_PPV_ARGS(candidate.ReleaseAndGetAddressOf())) != DXGI_ERROR_NOT_FOUND;
    ++i) {
    DXGI_ADAPTER_DESC3 desc{};
    candidate->GetDesc3(&desc);
    auto name = narrow(desc.Description);
    bool software = (desc.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE) != 0;
    if (software || lower(name).find(wanted) == std::string::npos) {
      continue;
    }
    if (try_adapter(candidate.Get())) {
      return {};
    }
    if (still_lost) {
      return fail(Errc::device_lost);
    }
    log_format(LogLevel::warning, "{} lacks Shader Model 6.6 or resource binding tier 3", name);
  }
  return fail(Errc::unsupported_gpu);
}

Result<void> DeviceState::read_capabilities()
{
  DXGI_ADAPTER_DESC3 desc{};
  adapter->GetDesc3(&desc);
  auto query = [&](D3D12_FEATURE name, auto data) {
    // Runtimes that do not know a feature leave it at zero, which means unsupported.
    feature(device.Get(), name, data);
    return data;
  };
  auto basic = query(D3D12_FEATURE_D3D12_OPTIONS, D3D12_FEATURE_DATA_D3D12_OPTIONS{});
  auto rays = query(D3D12_FEATURE_D3D12_OPTIONS5, D3D12_FEATURE_DATA_D3D12_OPTIONS5{});
  auto shading = query(D3D12_FEATURE_D3D12_OPTIONS6, D3D12_FEATURE_DATA_D3D12_OPTIONS6{});
  auto mesh = query(D3D12_FEATURE_D3D12_OPTIONS7, D3D12_FEATURE_DATA_D3D12_OPTIONS7{});
  auto graphs = query(D3D12_FEATURE_D3D12_OPTIONS21, D3D12_FEATURE_DATA_D3D12_OPTIONS21{});
  auto memory = query(D3D12_FEATURE_ARCHITECTURE1, D3D12_FEATURE_DATA_ARCHITECTURE1{});
  BOOL tearing = FALSE;
  factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
  capabilities = {
    .adapter = narrow(desc.Description),
    .vendor = desc.VendorId,
    .device = desc.DeviceId,
    .video_memory = desc.DedicatedVideoMemory,
    .integrated = memory.UMA != FALSE,
    .software = options.software,
    .shader_model = shader_model(device.Get()),
    .mesh_shaders = mesh.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1,
    .ray_tracing = rays.RaytracingTier >= D3D12_RAYTRACING_TIER_1_0,
    .inline_ray_tracing = rays.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1,
    .shading_rate = shading.VariableShadingRateTier >= D3D12_VARIABLE_SHADING_RATE_TIER_1,
    .shading_rate_image = shading.VariableShadingRateTier >= D3D12_VARIABLE_SHADING_RATE_TIER_2,
    .additional_shading_rates = shading.AdditionalShadingRatesSupported != FALSE,
    .shading_rate_tile = shading.ShadingRateImageTileSize,
    .sparse_textures = basic.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2,
    .sampler_feedback = mesh.SamplerFeedbackTier >= D3D12_SAMPLER_FEEDBACK_TIER_0_9,
    .work_graphs = graphs.WorkGraphsTier >= D3D12_WORK_GRAPHS_TIER_1_0,
    .tearing = tearing != FALSE,
  };
  return {};
}

Result<Queue> DeviceState::create_queue(D3D12_COMMAND_LIST_TYPE type, const wchar_t *name)
{
  Queue queue;
  D3D12_COMMAND_QUEUE_DESC desc{.Type = type};
  if (auto result = check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue.queue))); !result) {
    return fail(result.error());
  }
  queue.queue->SetName(name);
  auto fence = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&queue.fence));
  if (auto result = check(fence); !result) {
    return fail(result.error());
  }
  return queue;
}

Result<void> DeviceState::create_heaps()
{
  D3D12_DESCRIPTOR_HEAP_DESC desc{
    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
    view_limit,
    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
    0};
  if (auto result = check(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&views))); !result) {
    return result;
  }
  desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
  desc.NumDescriptors = sampler_limit;
  if (auto result = check(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&samplers))); !result) {
    return result;
  }
  D3D12_DESCRIPTOR_HEAP_DESC hidden{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, clear_view_limit};
  if (auto result = check(device->CreateDescriptorHeap(&hidden, IID_PPV_ARGS(&clear_views))); !result) {
    return result;
  }
  auto fence = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&tile_fence));
  if (auto result = check(fence); !result) {
    return result;
  }
  view_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_SHADER_RESOURCE_VIEW_DESC nothing{
    .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
    .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
    .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
    .Texture2D = {.MipLevels = 1},
  };
  device->CreateShaderResourceView(nullptr, &nothing, view_handle(no_index));
  sampler_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
  color_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  depth_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  return {};
}

Result<void> DeviceState::create_root()
{
  D3D12_ROOT_PARAMETER1 parameters[root_parameter_count]{};
  parameters[root_constants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[root_constants].Constants = {0, 0, constant_limit};
  for (u32 i = 0; i < 2; ++i) {
    parameters[root_uniforms + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[root_uniforms + i].Descriptor = {i + 1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
  }

  // Apart from the other constants, because some drivers clear those when an indirect draw replaces only one of them.
  parameters[root_draw].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[root_draw].Constants = {0, 1, 1};

  // In the order of shaders/include/dazzle/bindings.hlsli.
  struct Entry {
    D3D12_FILTER filter;
    D3D12_TEXTURE_ADDRESS_MODE wrap;
    D3D12_COMPARISON_FUNC compare = D3D12_COMPARISON_FUNC_NONE;
  };

  constexpr Entry entries[] = {
    {D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_WRAP},
    {D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP},
    {D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP},
    {D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP},
    {D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP},
    {D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_CLAMP},
    {D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
      D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
      D3D12_COMPARISON_FUNC_GREATER_EQUAL},
    {D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
      D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
      D3D12_COMPARISON_FUNC_LESS_EQUAL},
  };
  D3D12_STATIC_SAMPLER_DESC statics[std::size(entries)]{};
  for (u32 i = 0; i < std::size(entries); ++i) {
    statics[i] = {
      .Filter = entries[i].filter,
      .AddressU = entries[i].wrap,
      .AddressV = entries[i].wrap,
      .AddressW = entries[i].wrap,
      .MaxAnisotropy = 8,
      .ComparisonFunc = entries[i].compare,
      .MaxLOD = D3D12_FLOAT32_MAX,
      .ShaderRegister = i,
      .RegisterSpace = 1,
    };
  }
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1 = {
    root_parameter_count,
    parameters,
    static_cast<UINT>(std::size(statics)),
    statics,
    D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
      D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
      D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED,
  };
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> problem;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &problem))) {
    log(LogLevel::error, problem ? static_cast<const char *>(problem->GetBufferPointer()) : "Root signature failed");
    return fail(Errc::invalid_argument);
  }
  auto made = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
  if (auto result = check(made); !result) {
    return result;
  }

  auto signature =
    [&](D3D12_INDIRECT_ARGUMENT_TYPE type, u32 size, ComPtr<ID3D12CommandSignature> &out, bool constant = true) {
      D3D12_INDIRECT_ARGUMENT_DESC arguments[2]{};
      arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
      arguments[0].Constant = {root_draw, 0, 1};
      arguments[1].Type = type;
      D3D12_COMMAND_SIGNATURE_DESC command{size, constant ? 2u : 1u, constant ? arguments : arguments + 1, 0};
      return check(device->CreateCommandSignature(&command, constant ? root.Get() : nullptr, IID_PPV_ARGS(&out)));
    };
  auto draws = signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(DrawArguments), draw_arguments);
  if (!draws) {
    return draws;
  }
  auto indexed = signature(
    D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED,
    sizeof(DrawIndexedArguments),
    draw_indexed_arguments);
  if (!indexed) {
    return indexed;
  }
  if (capabilities.mesh_shaders) {
    auto mesh = signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, sizeof(MeshArguments), mesh_arguments);
    if (!mesh) {
      return mesh;
    }
  }
  auto batched = signature(
    D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED,
    sizeof(BatchedArguments),
    batched_arguments,
    false);
  if (!batched) {
    return batched;
  }
  return signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, sizeof(DispatchArguments), dispatch_arguments, false);
}

Result<void> DeviceState::create_slots()
{
  slots = std::make_unique<FrameSlot[]>(options.frames_in_flight);
  for (u32 i = 0; i < options.frames_in_flight; ++i) {
    auto &slot = slots[i];
    D3D12_DESCRIPTOR_HEAP_DESC targets{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, target_limit};
    if (auto made = check(device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&slot.color_targets))); !made) {
      return made;
    }
    targets.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    if (auto made = check(device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&slot.depth_targets))); !made) {
      return made;
    }
    D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, timing_limit * 2};
    if (auto made = check(device->CreateQueryHeap(&queries, IID_PPV_ARGS(&slot.queries))); !made) {
      return made;
    }
    auto results = create_chunk(timing_limit * 2 * sizeof(u64), D3D12_HEAP_TYPE_READBACK);
    if (!results) {
      return fail(results.error());
    }
    slot.query_results = results->allocation;
    slot.query_data = reinterpret_cast<const u64 *>(results->data);
  }
  return {};
}

Result<void> DeviceState::checked(HRESULT result)
{
  auto out = check(result);
  if (!out && out.error() == Errc::device_lost) {
    report_lost();
  }
  return out;
}

void DeviceState::report_lost()
{
  lost = true;
  if (reported.exchange(true)) {
    return;
  }
  log_format(
    LogLevel::error,
    "The graphics device was lost (0x{:08x})",
    static_cast<u32>(device->GetDeviceRemovedReason()));
  ComPtr<ID3D12DeviceRemovedExtendedData> dred;
  if (FAILED(device.As(&dred))) {
    return;
  }
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT crumbs{};
  if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&crumbs))) {
    for (auto *node = crumbs.pHeadAutoBreadcrumbNode; node; node = node->pNext) {
      u32 done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
      // Lists that never started or finished are not to blame.
      if (done == 0 || done >= node->BreadcrumbCount) {
        continue;
      }
      std::string name = node->pCommandListDebugNameW ? narrow(node->pCommandListDebugNameW) : "an unnamed pass";
      log_format(
        LogLevel::error,
        "It stopped in {} after {} of {} operations, at operation type {}",
        name,
        done,
        node->BreadcrumbCount,
        static_cast<u32>(node->pCommandHistory[done]));
    }
  }
  D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
  if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault)) && fault.PageFaultVA) {
    log_format(LogLevel::error, "A shader used memory that does not exist, at 0x{:x}", fault.PageFaultVA);
    for (auto *node = fault.pHeadRecentFreedAllocationNode; node; node = node->pNext) {
      std::string name = node->ObjectNameW ? narrow(node->ObjectNameW) : "an unnamed object";
      log_format(LogLevel::error, "It was destroyed a moment before: {}", name);
    }
  }
}

Result<void> DeviceState::wait_for(const Queue &queue, u64 value)
{
  if (queue.completed() >= value) {
    return {};
  }
  // With no event, the call itself blocks.
  return checked(queue.fence->SetEventOnCompletion(value, nullptr));
}

void DeviceState::retire(Retired object)
{
  {
    std::scoped_lock lock(uploader.mutex);
    object.copy = uploader.queue.last + (uploader.open.commands.list ? 1 : 0);
  }
  std::scoped_lock lock(retire_mutex);
  object.frame = frame;
  retired.push_back(std::move(object));
}

void DeviceState::collect()
{
  std::scoped_lock lock(retire_mutex);
  // A lost device reports the largest value, which also counts as finished.
  u64 done[] = {queues[graphics_queue].completed(), queues[compute_queue].completed()};
  for (u64 number = completed_frame + 1; number <= frame; ++number) {
    auto &slot = slots[number % options.frames_in_flight];
    bool finished = slot.pending && slot.number == number && done[graphics_queue] >= slot.finished_by.on[0] &&
      done[compute_queue] >= slot.finished_by.on[1];
    if (!finished) {
      break;
    }
    slot.pending = false;
    completed_frame = number;

    reads.insert(
      reads.end(),
      std::make_move_iterator(slot.reads.begin()),
      std::make_move_iterator(slot.reads.end()));
    slot.reads.clear();

    LARGE_INTEGER cpu_rate;
    QueryPerformanceFrequency(&cpu_rate);
    // Resizing keeps the names, and most frames have the same passes.
    timings.resize(slot.pass_count);
    f64 rate[queue_count]{};
    for (u32 i = 0; i < queue_count; ++i) {
      u64 value = 0;
      queues[i].queue->GetTimestampFrequency(&value);
      rate[i] = value ? 1000.0 / static_cast<f64>(value) : 0;
    }
    // Each queue has its own clock, so go through the one of the processor.
    auto moment = [&](const TimedPass &timed, u32 offset) {
      auto ticks = static_cast<i64>(slot.query_data[timed.query + offset] - slot.gpu_clock[timed.queue]);
      auto base = static_cast<i64>(slot.cpu_clock[timed.queue] - slot.cpu_clock[graphics_queue]);
      return static_cast<f64>(ticks) * rate[timed.queue] +
        static_cast<f64>(base) * 1000.0 / static_cast<f64>(cpu_rate.QuadPart);
    };
    f64 first = 0;
    for (std::size_t i = 0; i < slot.pass_count; ++i) {
      auto &timed = slot.passes[i];
      auto start = moment(timed, 0);
      first = i ? std::min(first, start) : start;
      auto &out = timings[i];
      out.name = timed.name;
      out.start_ms = start;
      out.gpu_ms = moment(timed, 1) - start;
      out.cpu_ms = timed.cpu_ms;
      out.async = timed.queue == compute_queue;
    }
    for (auto &timing : timings) {
      timing.start_ms -= first;
    }
  }

  auto copied = uploader.queue.completed();
  std::erase_if(retired, [&](Retired &object) {
    if (object.frame > completed_frame || object.copy > copied) {
      return false;
    }
    free_views_now(object.descriptors);
    free_tiles(object.tiles);
    if (object.evicted) {
      ID3D12Pageable *pageable = object.evicted.Get();
      device->Evict(1, &pageable);
    }
    return true;
  });
}

Result<void> DeviceState::wait_idle()
{
  auto uploaded = flush_uploads();
  if (!uploaded) {
    return fail(uploaded.error());
  }
  if (auto waited = wait_for(uploader.queue, *uploaded); !waited) {
    return waited;
  }
  for (auto &queue : queues) {
    if (auto waited = wait_for(queue, queue.last); !waited) {
      return waited;
    }
  }
  collect();
  return {};
}

DeviceState::~DeviceState()
{
  require(!frame_open, "A Device was destroyed while a Frame still existed");
  {
    std::unique_lock lock(compile_mutex);
    compiled.wait(lock, [this] {
      return compiling == 0;
    });
  }
  if (!device) {
    return;
  }
  if (slots) {
    (void)wait_idle();
    if (!options.pipeline_cache.empty() && !lost) {
      if (auto saved = save_library(); !saved) {
        log_format(LogLevel::warning, "The pipeline cache was not saved: {}", saved.error().message());
      }
    }
  }
  if (messages) {
    messages->UnregisterMessageCallback(message_cookie);
  }
}

} // namespace detail

Result<Device> Device::create(const DeviceOptions &options)
{
  auto state = std::make_unique<detail::DeviceState>();
  state->options = options;
  state->options.frames_in_flight = std::clamp(options.frames_in_flight, 1u, 4u);
  if (auto opened = state->open(); !opened) {
    return fail(opened.error());
  }
  Device device(std::move(state));
  if (auto ready = detail::create_mip_pipelines(device); !ready) {
    return fail(ready.error());
  }
  return device;
}

Device::Device(std::unique_ptr<detail::DeviceState> state) noexcept : state_(std::move(state))
{
}

Device::~Device() = default;
Device::Device(Device &&) noexcept = default;
Device &Device::operator=(Device &&) noexcept = default;

const Capabilities &Device::capabilities() const noexcept
{
  return state_->capabilities;
}

MemoryInfo Device::memory() const
{
  D3D12MA::Budget local{};
  state_->allocator->GetBudget(&local, nullptr);
  return {local.UsageBytes, local.BudgetBytes};
}

Result<void> Device::wait_idle()
{
  return state_->wait_idle();
}

std::optional<std::vector<std::byte>> Device::read(Readback readback)
{
  std::vector<std::byte> bytes;
  return state_->read(readback, bytes) ? std::optional(std::move(bytes)) : std::nullopt;
}

bool Device::read(Readback readback, std::vector<std::byte> &out)
{
  return state_->read(readback, out);
}

detail::PendingRead detail::DeviceState::start_read(u64 size)
{
  {
    std::scoped_lock lock(retire_mutex);
    // Not in much more than it needs, or small reads would take the room of large ones.
    auto found = std::ranges::find_if(spare_reads, [&](const PendingRead &spare) {
      return spare.room >= size && spare.room <= size * 2;
    });
    if (found != spare_reads.end()) {
      auto read = std::move(*found);
      spare_reads.erase(found);
      read.id = next_read++;
      return read;
    }
  }
  auto chunk = create_chunk(size, D3D12_HEAP_TYPE_READBACK);
  if (!chunk) {
    return {};
  }
  return {.id = next_read++, .allocation = chunk->allocation, .room = size, .data = chunk->data};
}

bool detail::DeviceState::read(Readback readback, std::vector<std::byte> &out)
{
  collect();
  std::scoped_lock lock(retire_mutex);
  auto found = std::ranges::find(reads, readback.id, &PendingRead::id);
  if (found == reads.end()) {
    return false;
  }
  auto &read = *found;
  out.resize(read.row_size * read.rows);
  for (u64 row = 0; row < read.rows; ++row) {
    std::memcpy(out.data() + row * read.row_size, read.data + row * read.row_pitch, read.row_size);
  }
  constexpr std::size_t kept = 8;
  if (spare_reads.size() == kept) {
    spare_reads.erase(spare_reads.begin());
  }
  spare_reads.push_back(std::move(read));
  reads.erase(found);
  return true;
}

std::vector<PassTiming> Device::timings() const
{
  std::scoped_lock lock(state_->retire_mutex);
  return state_->timings;
}

u32 Device::validation_errors() const noexcept
{
  return state_->errors;
}

bool Device::lost() const noexcept
{
  return state_->lost;
}

void *Device::native_device() const noexcept
{
  return state_->device.Get();
}

void *Device::native_queue() const noexcept
{
  return state_->queues[detail::graphics_queue].queue.Get();
}

void *Device::native_resource(Texture texture) const noexcept
{
  return state_->texture(texture).resource.Get();
}

void *Device::native_resource(Buffer buffer) const noexcept
{
  return state_->buffer(buffer).resource.Get();
}

} // namespace dazzle
