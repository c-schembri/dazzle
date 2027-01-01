#include "state.hpp"
#include <algorithm>

namespace dazzle {

namespace detail {

namespace {

constexpr u64 tile_size = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;
constexpr u32 heap_tiles = 256;

u64 tile_key(u32 subresource, u32 x, u32 y, u32 z)
{
  return static_cast<u64>(subresource) << 48 | static_cast<u64>(z) << 32 | static_cast<u64>(y) << 16 | x;
}

struct TileGrid {
  u32 width;
  u32 height;
  u32 depth;
};

TileGrid grid_of(const TextureObject &object, u32 mip)
{
  auto &layout = object.sparse->layout;
  auto count = [&](u32 size, u32 tile) {
    return (std::max(1u, size >> mip) + tile - 1) / tile;
  };
  auto &desc = object.desc;
  return {
    count(desc.width, layout.tile_width),
    count(desc.height, layout.tile_height),
    count(desc.depth, layout.tile_depth)};
}

// Calls visit(key, coordinate) for each tile of some regions.
template <class F>
void each_tile(const TextureObject &object, std::span<const TileRegion> regions, F &&visit)
{
  for (auto &region : regions) {
    bool exists = region.mip < object.sparse->layout.tiled_mips && region.layer < object.desc.layers;
    require(exists, "This level or layer has no tiles to map");
    auto grid = grid_of(object, region.mip);
    bool inside = region.x + region.width <= grid.width && region.y + region.height <= grid.height &&
      region.z + region.depth <= grid.depth;
    require(inside, "A tile region reaches beyond its texture");
    auto subresource = region.mip + region.layer * object.desc.mips;
    for (u32 z = region.z; z < region.z + region.depth; ++z) {
      for (u32 y = region.y; y < region.y + region.height; ++y) {
        for (u32 x = region.x; x < region.x + region.width; ++x) {
          visit(tile_key(subresource, x, y, z), D3D12_TILED_RESOURCE_COORDINATE{x, y, z, subresource});
        }
      }
    }
  }
}

} // namespace

Result<Tile> DeviceState::allocate_tile(bool targets)
{
  std::scoped_lock lock(tile_mutex);
  for (u32 i = 0; i < tile_heaps.size(); ++i) {
    auto &heap = tile_heaps[i];
    if (heap.targets == targets && !heap.free.empty()) {
      auto index = heap.free.back();
      heap.free.pop_back();
      return Tile{i, index};
    }
  }
  D3D12_HEAP_DESC desc{
    .SizeInBytes = heap_tiles * tile_size,
    .Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT},
    .Flags = targets ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES,
  };
  TileHeap heap{.targets = targets};
  if (auto made = checked(device->CreateHeap(&desc, IID_PPV_ARGS(&heap.heap))); !made) {
    return fail(made.error());
  }
  heap.heap->SetName(L"Tiles");
  for (u32 i = heap_tiles; i-- > 1;) {
    heap.free.push_back(i);
  }
  tile_heaps.push_back(std::move(heap));
  return Tile{static_cast<u32>(tile_heaps.size() - 1), 0};
}

void DeviceState::free_tiles(std::span<const Tile> tiles)
{
  std::scoped_lock lock(tile_mutex);
  for (auto tile : tiles) {
    tile_heaps[tile.heap].free.push_back(tile.index);
  }
}

Result<void> DeviceState::set_up_sparse(TextureObject &object)
{
  UINT total = 0;
  D3D12_PACKED_MIP_INFO packed{};
  D3D12_TILE_SHAPE shape{};
  UINT count = 0;
  device->GetResourceTiling(object.resource.Get(), &total, &packed, &shape, &count, 0, nullptr);
  object.sparse = std::make_unique<SparseState>();
  object.sparse->layout =
    {shape.WidthInTexels, shape.HeightInTexels, shape.DepthInTexels, static_cast<u32>(packed.NumStandardMips)};
  if (!packed.NumPackedMips || !packed.NumTilesForPackedMips) {
    return {};
  }
  for (u32 layer = 0; layer < object.desc.layers; ++layer) {
    for (u32 i = 0; i < packed.NumTilesForPackedMips; ++i) {
      auto tile = allocate_tile(object.desc.target);
      if (!tile) {
        return fail(tile.error());
      }
      object.sparse->packed.push_back(*tile);
      D3D12_TILED_RESOURCE_COORDINATE place{i, 0, 0, packed.NumStandardMips + layer * object.desc.mips};
      D3D12_TILE_REGION_SIZE one{1, FALSE, 0, 0, 0};
      std::scoped_lock lock(tile_mutex);
      UINT start = tile->index;
      UINT length = 1;
      queues[graphics_queue].queue->UpdateTileMappings(
        object.resource.Get(),
        1,
        &place,
        &one,
        tile_heaps[tile->heap].heap.Get(),
        1,
        nullptr,
        &start,
        &length,
        D3D12_TILE_MAPPING_FLAG_NONE);
    }
  }
  std::scoped_lock lock(uploader.mutex);
  return checked(queues[graphics_queue].queue->Signal(tile_fence.Get(), ++tile_value));
}

} // namespace detail

SparseLayout Device::sparse_layout(Texture texture) const
{
  auto &object = state_->texture(texture);
  detail::require(object.sparse != nullptr, "This texture was not created as sparse");
  return object.sparse->layout;
}

Result<void> Device::map_tiles(Texture texture, std::span<const TileRegion> regions)
{
  using namespace detail;
  auto &object = state_->texture(texture);
  require(object.sparse != nullptr, "This texture was not created as sparse");
  std::vector<std::pair<D3D12_TILED_RESOURCE_COORDINATE, Tile>> added;
  Result<void> result;
  each_tile(object, regions, [&](u64 key, const D3D12_TILED_RESOURCE_COORDINATE &place) {
    if (!result || object.sparse->tiles.contains(key)) {
      return;
    }
    auto tile = state_->allocate_tile(object.desc.target);
    if (!tile) {
      result = fail(tile.error());
      return;
    }
    object.sparse->tiles.emplace(key, *tile);
    added.emplace_back(place, *tile);
  });
  // One call for each heap, which takes any number of separate tiles.
  std::ranges::sort(added, {}, [](const auto &entry) {
    return entry.second.heap;
  });
  auto *queue = state_->queues[graphics_queue].queue.Get();
  for (std::size_t first = 0; first < added.size();) {
    auto heap = added[first].second.heap;
    std::vector<D3D12_TILED_RESOURCE_COORDINATE> places;
    std::vector<UINT> starts;
    for (; first < added.size() && added[first].second.heap == heap; ++first) {
      places.push_back(added[first].first);
      starts.push_back(added[first].second.index);
    }
    std::vector<D3D12_TILE_REGION_SIZE> sizes(places.size(), D3D12_TILE_REGION_SIZE{1, FALSE, 0, 0, 0});
    std::vector<UINT> lengths(places.size(), 1);
    auto count = static_cast<UINT>(places.size());
    std::scoped_lock lock(state_->tile_mutex);
    queue->UpdateTileMappings(
      object.resource.Get(),
      count,
      places.data(),
      sizes.data(),
      state_->tile_heaps[heap].heap.Get(),
      count,
      nullptr,
      starts.data(),
      lengths.data(),
      D3D12_TILE_MAPPING_FLAG_NONE);
  }
  if (!added.empty()) {
    std::scoped_lock lock(state_->uploader.mutex);
    auto signalled = state_->checked(queue->Signal(state_->tile_fence.Get(), ++state_->tile_value));
    return result ? signalled : result;
  }
  return result;
}

void Device::unmap_tiles(Texture texture, std::span<const TileRegion> regions)
{
  using namespace detail;
  auto &object = state_->texture(texture);
  require(object.sparse != nullptr, "This texture was not created as sparse");
  std::vector<D3D12_TILED_RESOURCE_COORDINATE> places;
  std::vector<Tile> tiles;
  each_tile(object, regions, [&](u64 key, const D3D12_TILED_RESOURCE_COORDINATE &place) {
    auto found = object.sparse->tiles.find(key);
    if (found != object.sparse->tiles.end()) {
      places.push_back(place);
      tiles.push_back(found->second);
      object.sparse->tiles.erase(found);
    }
  });
  if (places.empty()) {
    return;
  }
  std::vector<D3D12_TILE_REGION_SIZE> sizes(places.size(), D3D12_TILE_REGION_SIZE{1, FALSE, 0, 0, 0});
  auto flag = D3D12_TILE_RANGE_FLAG_NULL;
  auto count = static_cast<UINT>(places.size());
  state_->queues[graphics_queue].queue->UpdateTileMappings(
    object.resource.Get(),
    count,
    places.data(),
    sizes.data(),
    nullptr,
    1,
    &flag,
    nullptr,
    &count,
    D3D12_TILE_MAPPING_FLAG_NONE);
  // Frames that are still running may look at the old memory.
  state_->retire({.tiles = std::move(tiles)});
}

u64 Device::tile_ticket() const
{
  std::scoped_lock lock(state_->uploader.mutex);
  return state_->tile_value;
}

bool Device::tiles_ready(u64 ticket) const
{
  return state_->tile_fence->GetCompletedValue() >= ticket;
}

Result<Texture> Device::create_feedback(Texture texture, u32 region)
{
  using namespace detail;
  if (!state_->capabilities.sampler_feedback) {
    return fail(Errc::unsupported_feature);
  }
  auto &paired = state_->texture(texture);
  auto &desc = paired.desc;
  bool valid = desc.kind == TextureKind::flat && desc.samples == 1 && region >= 4 && !(region & (region - 1)) &&
    region <= desc.width / 2 && region <= desc.height / 2;
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  ComPtr<ID3D12Device8> device;
  state_->device.As(&device);
  D3D12_RESOURCE_DESC1 native{
    .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
    .Width = desc.width,
    .Height = desc.height,
    .DepthOrArraySize = static_cast<UINT16>(desc.layers),
    .MipLevels = static_cast<UINT16>(desc.mips),
    .Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE,
    .SampleDesc = {1, 0},
    .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
    .SamplerFeedbackMipRegion = {region, region, 1},
  };
  D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  TextureObject object;
  object.feedback = true;
  object.desc = {
    .format = Format::r8_uint,
    .width = desc.width,
    .height = desc.height,
    .layers = desc.layers,
    .mips = desc.mips,
    .storage = true,
    .name = desc.name + " feedback",
  };
  auto made = device->CreateCommittedResource2(
    &heap,
    D3D12_HEAP_FLAG_NONE,
    &native,
    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
    nullptr,
    nullptr,
    IID_PPV_ARGS(&object.resource));
  if (auto result = state_->checked(made); !result) {
    return fail(result.error());
  }
  auto index = state_->allocate_view();
  device->CreateSamplerFeedbackUnorderedAccessView(
    paired.resource.Get(),
    object.resource.Get(),
    state_->view_handle(index));
  object.storage.push_back(index);
  object.paired = paired.resource;
  auto handle = state_->add_texture(std::move(object));
  if (handle) {
    auto &added = state_->texture(*handle);
    std::ranges::fill(added.states, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  return handle;
}

void Device::evict(Texture texture)
{
  auto &object = state_->texture(texture);
  detail::require(object.desc.evictable, "This texture was not created as evictable");
  state_->retire({.evicted = object.resource});
}

void Device::evict(Buffer buffer)
{
  auto &object = state_->buffer(buffer);
  detail::require(object.desc.evictable, "This buffer was not created as evictable");
  state_->retire({.evicted = object.resource});
}

Result<void> Device::make_resident(Texture texture)
{
  ID3D12Pageable *pageable = state_->texture(texture).resource.Get();
  return state_->checked(state_->device->MakeResident(1, &pageable));
}

Result<void> Device::make_resident(Buffer buffer)
{
  ID3D12Pageable *pageable = state_->buffer(buffer).resource.Get();
  return state_->checked(state_->device->MakeResident(1, &pageable));
}

namespace {

struct ClearHandles {
  D3D12_CPU_DESCRIPTOR_HANDLE hidden;
  D3D12_GPU_DESCRIPTOR_HANDLE visible;
};

// Clearing wants the same view twice: where shaders see it, and where only the CPU does.
ClearHandles clear_handles(detail::DeviceState &device, u32 index)
{
  ClearHandles handles{
    device.clear_views->GetCPUDescriptorHandleForHeapStart(),
    device.views->GetGPUDescriptorHandleForHeapStart()};
  auto place = device.clear_view++ % detail::clear_view_limit;
  handles.hidden.ptr += static_cast<std::size_t>(place) * device.view_size;
  handles.visible.ptr += static_cast<u64>(index) * device.view_size;
  return handles;
}

template <class F>
void clear_levels(detail::PassState &state, Texture texture, F &&clear)
{
  auto &device = state.frame->device;
  auto &object = device.texture(texture);
  detail::require(!object.storage.empty() && !object.feedback, "clear() needs a texture with storage");
  for (u32 mip = 0; mip < object.desc.mips && state.list; ++mip) {
    auto handles = clear_handles(device, object.storage[mip]);
    device.write_storage_view(object.resource.Get(), object.desc, mip, false, handles.hidden);
    clear(handles, object.resource.Get());
  }
}

} // namespace

void ComputePass::clear(Texture texture, std::array<f32, 4> value)
{
  detail::require(state_ && !state_->ended, "This pass has already ended");
  clear_levels(*state_, texture, [&](const ClearHandles &handles, ID3D12Resource *resource) {
    state_->list->ClearUnorderedAccessViewFloat(handles.visible, handles.hidden, resource, value.data(), 0, nullptr);
  });
}

void ComputePass::clear(Texture texture, std::array<u32, 4> value)
{
  detail::require(state_ && !state_->ended, "This pass has already ended");
  clear_levels(*state_, texture, [&](const ClearHandles &handles, ID3D12Resource *resource) {
    state_->list->ClearUnorderedAccessViewUint(handles.visible, handles.hidden, resource, value.data(), 0, nullptr);
  });
}

void ComputePass::clear_feedback(Texture feedback)
{
  detail::require(state_ && !state_->ended, "This pass has already ended");
  auto &device = state_->frame->device;
  auto &object = device.texture(feedback);
  detail::require(object.feedback, "clear_feedback() needs a texture from create_feedback()");
  if (!state_->list) {
    return;
  }
  auto handles = clear_handles(device, object.storage[0]);
  detail::ComPtr<ID3D12Device8> creator;
  device.device.As(&creator);
  creator->CreateSamplerFeedbackUnorderedAccessView(object.paired.Get(), object.resource.Get(), handles.hidden);
  // The values do not matter for these formats.
  constexpr UINT zero[4]{};
  state_->list->ClearUnorderedAccessViewUint(handles.visible, handles.hidden, object.resource.Get(), zero, 0, nullptr);
}

void CopyPass::read_feedback(Texture feedback, Texture destination)
{
  detail::require(state_ && !state_->ended, "This pass has already ended");
  auto &device = state_->frame->device;
  auto &from = device.texture(feedback);
  auto &to = device.texture(destination);
  detail::require(
    from.feedback && to.desc.format == Format::r8_uint,
    "read_feedback() needs a feedback and an r8_uint texture");
  if (state_->list) {
    state_->list->ResolveSubresourceRegion(
      to.resource.Get(),
      D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
      0,
      0,
      from.resource.Get(),
      D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
      nullptr,
      DXGI_FORMAT_R8_UINT,
      D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK);
  }
}

Result<WorkGraph> Device::create_work_graph(const WorkGraphDesc &desc)
{
  using namespace detail;
  if (!state_->capabilities.work_graphs) {
    return fail(Errc::unsupported_feature);
  }
  if (!desc.library) {
    return fail(Errc::invalid_argument);
  }
  constexpr wchar_t program[] = L"Graph";
  D3D12_DXIL_LIBRARY_DESC library{};
  library.DXILLibrary = {desc.library.code().data(), desc.library.code().size()};
  D3D12_GLOBAL_ROOT_SIGNATURE root{state_->root.Get()};
  D3D12_WORK_GRAPH_DESC graph{program, D3D12_WORK_GRAPH_FLAG_INCLUDE_ALL_AVAILABLE_NODES};
  D3D12_STATE_SUBOBJECT parts[] = {
    {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library},
    {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &root},
    {D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH, &graph},
  };
  D3D12_STATE_OBJECT_DESC native{D3D12_STATE_OBJECT_TYPE_EXECUTABLE, static_cast<UINT>(std::size(parts)), parts};
  WorkGraphObject object;
  auto made = state_->device->CreateStateObject(&native, IID_PPV_ARGS(&object.state));
  if (FAILED(made)) {
    log_format(LogLevel::error, "Work graph {} failed", desc.name);
    return fail(native_error(made) == Errc::device_lost ? Errc::device_lost : Errc::invalid_shader);
  }
  object.state->SetName(wide(desc.name).c_str());
  ComPtr<ID3D12StateObjectProperties1> properties;
  ComPtr<ID3D12WorkGraphProperties> graphs;
  object.state.As(&properties);
  object.state.As(&graphs);
  object.program = properties->GetProgramIdentifier(program);
  D3D12_WORK_GRAPH_MEMORY_REQUIREMENTS memory{};
  graphs->GetWorkGraphMemoryRequirements(graphs->GetWorkGraphIndex(program), &memory);
  if (memory.MaxSizeInBytes) {
    auto backing = state_->create_ray_buffer(memory.MaxSizeInBytes, false, desc.name + " memory");
    if (!backing) {
      return fail(backing.error());
    }
    object.memory = *backing;
  }
  return state_->work_graphs.add(std::move(object));
}

void Device::destroy(WorkGraph graph)
{
  detail::WorkGraphObject object;
  if (state_->work_graphs.remove(graph, object)) {
    state_->retire({.object = object.state});
    destroy(object.memory);
  }
}

bool ComputePass::bind(WorkGraph graph)
{
  detail::require(state_ && !state_->ended, "This pass has already ended");
  auto &device = state_->frame->device;
  auto *object = device.work_graphs.find(graph);
  detail::require(object, "This work graph was destroyed or never existed");
  state_->graph = object;
  state_->ready = false;
  detail::ComPtr<ID3D12GraphicsCommandList10> list;
  if (!state_->list || FAILED(state_->list->QueryInterface(IID_PPV_ARGS(&list)))) {
    return false;
  }
  D3D12_SET_PROGRAM_DESC program{.Type = D3D12_PROGRAM_TYPE_WORK_GRAPH};
  program.WorkGraph.ProgramIdentifier = object->program;
  if (!object->initialized) {
    program.WorkGraph.Flags = D3D12_SET_WORK_GRAPH_FLAG_INITIALIZE;
  }
  if (object->memory) {
    auto &memory = device.buffer(object->memory);
    program.WorkGraph.BackingMemory = {memory.address, memory.desc.size};
    // An earlier pass may still be using it.
    storage_barrier(object->memory);
  }
  object->initialized = true;
  list->SetProgram(&program);
  return true;
}

void ComputePass::start_graph(const void *records, u32 count, u32 stride)
{
  detail::require(state_ && !state_->ended && state_->graph, "dispatch_graph() needs a bound work graph");
  detail::ComPtr<ID3D12GraphicsCommandList10> list;
  if (!state_->list || FAILED(state_->list->QueryInterface(IID_PPV_ARGS(&list)))) {
    return;
  }
  D3D12_DISPATCH_GRAPH_DESC desc{.Mode = D3D12_DISPATCH_MODE_NODE_CPU_INPUT};
  desc.NodeCPUInput = {0, count, records, stride};
  list->DispatchGraph(&desc);
}

} // namespace dazzle
