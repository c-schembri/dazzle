#include "copy.hpp"
#include "state.hpp"
#include <algorithm>
#include <atomic>

namespace dazzle {

namespace detail {

namespace {

D3D12_TEXTURE_ADDRESS_MODE address_mode(Wrap wrap)
{
  switch (wrap) {
  case Wrap::mirror:
    return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
  case Wrap::clamp:
    return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  case Wrap::border:
    return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
  default:
    return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
  }
}

D3D12_FILTER filter_mode(Filter filter, bool compare)
{
  auto mode = D3D12_FILTER_MIN_MAG_MIP_POINT;
  if (filter == Filter::linear) {
    mode = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  } else if (filter == Filter::anisotropic) {
    mode = D3D12_FILTER_ANISOTROPIC;
  }
  return compare ? static_cast<D3D12_FILTER>(mode | D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT) : mode;
}

} // namespace

u32 DeviceState::allocate_view()
{
  std::scoped_lock lock(view_mutex);
  if (!free_views.empty()) {
    auto index = free_views.back();
    free_views.pop_back();
    return index;
  }
  require(view_count < view_limit, "More than 262144 views exist at once");
  return view_count++;
}

void DeviceState::free_views_now(std::span<const u32> indices)
{
  std::scoped_lock lock(view_mutex);
  free_views.insert(free_views.end(), indices.begin(), indices.end());
}

D3D12_CPU_DESCRIPTOR_HANDLE DeviceState::view_handle(u32 index) const
{
  auto handle = views->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<std::size_t>(index) * view_size;
  return handle;
}

u32 DeviceState::make_sampled(
  ID3D12Resource *resource,
  const TextureDesc &desc,
  const TextureRange &range,
  bool stencil,
  bool as_array)
{
  auto &format = native_format(desc.format);
  auto mips = range.mips == all ? desc.mips - range.mip : range.mips;
  auto layers = range.layers == all ? desc.layers - range.layer : range.layers;
  D3D12_SHADER_RESOURCE_VIEW_DESC view{};
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Format = stencil ? DXGI_FORMAT_X32_TYPELESS_G8X24_UINT : format.view;
  u32 plane = stencil ? 1 : 0;
  bool whole_cubes = range.layer % 6 == 0 && layers % 6 == 0;
  if (desc.kind == TextureKind::volume) {
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    view.Texture3D = {range.mip, mips, 0};
  } else if (desc.kind == TextureKind::cube && whole_cubes) {
    if (desc.layers == 6) {
      view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
      view.TextureCube = {range.mip, mips, 0};
    } else {
      view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
      view.TextureCubeArray = {range.mip, mips, range.layer, layers / 6, 0};
    }
  } else if (desc.samples > 1) {
    if (desc.layers == 1) {
      view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
    } else {
      view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
      view.Texture2DMSArray = {range.layer, layers};
    }
  } else if (desc.layers == 1 && !as_array) {
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D = {range.mip, mips, plane, 0};
  } else {
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray = {range.mip, mips, range.layer, layers, plane, 0};
  }
  auto index = allocate_view();
  device->CreateShaderResourceView(resource, &view, view_handle(index));
  return index;
}

u32 DeviceState::make_storage(ID3D12Resource *resource, const TextureDesc &desc, u32 mip, bool as_array)
{
  auto index = allocate_view();
  write_storage_view(resource, desc, mip, as_array, view_handle(index));
  return index;
}

void DeviceState::write_storage_view(
  ID3D12Resource *resource,
  const TextureDesc &desc,
  u32 mip,
  bool as_array,
  D3D12_CPU_DESCRIPTOR_HANDLE place)
{
  D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
  view.Format = native_format(desc.format).storage;
  if (desc.kind == TextureKind::volume) {
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    view.Texture3D = {mip, 0, std::max(1u, desc.depth >> mip)};
  } else if (desc.layers > 1 || as_array) {
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray = {mip, 0, desc.layers, 0};
  } else {
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    view.Texture2D = {mip, 0};
  }
  device->CreateUnorderedAccessView(resource, nullptr, &view, place);
}

u32 DeviceState::make_buffer_view(ID3D12Resource *resource, u64 offset, u64 size, u32 stride, bool storage)
{
  auto element = stride ? stride : 4;
  auto count = static_cast<UINT>(size / element);
  auto index = allocate_view();
  if (storage) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    view.Format = stride ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
    view.Buffer = {offset / element, count, stride, 0, stride ? D3D12_BUFFER_UAV_FLAG_NONE : D3D12_BUFFER_UAV_FLAG_RAW};
    device->CreateUnorderedAccessView(resource, nullptr, &view, view_handle(index));
  } else {
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Format = stride ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
    view.Buffer = {offset / element, count, stride, stride ? D3D12_BUFFER_SRV_FLAG_NONE : D3D12_BUFFER_SRV_FLAG_RAW};
    device->CreateShaderResourceView(resource, &view, view_handle(index));
  }
  return index;
}

Result<Texture> DeviceState::add_texture(TextureObject object)
{
  auto &desc = object.desc;
  object.resource->SetName(wide(desc.name).c_str());
  object.states.assign(static_cast<std::size_t>(desc.mips) * desc.layers, D3D12_RESOURCE_STATE_COMMON);
  object.needed.assign(object.states.size(), no_state);
  if (!object.feedback) {
    object.sampled = make_sampled(object.resource.Get(), desc, {}, false);
  }
  if (desc.storage && !object.feedback) {
    for (u32 mip = 0; mip < desc.mips; ++mip) {
      object.storage.push_back(make_storage(object.resource.Get(), desc, mip, false));
    }
  }
  auto handle = textures.add(std::move(object));
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  return handle;
}

Result<UploadChunk> DeviceState::create_chunk(u64 size, D3D12_HEAP_TYPE type)
{
  D3D12_RESOURCE_DESC desc{
    .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
    .Width = size,
    .Height = 1,
    .DepthOrArraySize = 1,
    .MipLevels = 1,
    .SampleDesc = {1, 0},
    .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  D3D12MA::ALLOCATION_DESC memory{.HeapType = type};
  bool readback = type == D3D12_HEAP_TYPE_READBACK;
  auto state = readback ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_GENERIC_READ;
  UploadChunk chunk{.size = size};
  auto made = allocator->CreateResource(&memory, &desc, state, nullptr, &chunk.allocation, IID_NULL, nullptr);
  if (auto result = checked(made); !result) {
    return fail(result.error());
  }
  auto *resource = chunk.allocation->GetResource();
  D3D12_RANGE nothing{};
  void *data = nullptr;
  if (auto result = checked(resource->Map(0, readback ? nullptr : &nothing, &data)); !result) {
    return fail(result.error());
  }
  chunk.data = static_cast<std::byte *>(data);
  chunk.address = resource->GetGPUVirtualAddress();
  return chunk;
}

Result<void> DeviceState::start_upload()
{
  auto &up = uploader;
  while (!up.running.empty() && up.queue.completed() >= up.running.front().value) {
    auto &batch = up.running.front();
    for (auto &chunk : batch.chunks) {
      // Nobody else still writes into it.
      if (chunk.use_count() == 1 && chunk->size == upload_chunk && up.spare.size() < 4) {
        chunk->used = 0;
        up.spare.push_back(std::move(chunk));
      }
      chunk.reset();
    }
    up.free.push_back(std::move(batch.commands));
    up.running.pop_front();
  }
  if (up.open.commands.list) {
    return {};
  }
  CommandList commands;
  if (!up.free.empty()) {
    commands = std::move(up.free.back());
    up.free.pop_back();
    commands.allocator->Reset();
    if (auto reset = checked(commands.list->Reset(commands.allocator.Get(), nullptr)); !reset) {
      return reset;
    }
  } else {
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_COPY;
    if (auto made = checked(device->CreateCommandAllocator(type, IID_PPV_ARGS(&commands.allocator))); !made) {
      return made;
    }
    auto list = device->CreateCommandList(0, type, commands.allocator.Get(), nullptr, IID_PPV_ARGS(&commands.list));
    if (auto made = checked(list); !made) {
      return made;
    }
    commands.list->SetName(L"Uploads");
  }
  up.open.commands = std::move(commands);
  return {};
}

std::shared_ptr<UploadChunk> DeviceState::reserve_upload(u64 size, u64 &offset)
{
  constexpr u64 alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  auto &up = uploader;
  if (size > upload_chunk / 2) {
    offset = 0;
    auto chunk = create_chunk(size);
    return chunk ? std::make_shared<UploadChunk>(std::move(*chunk)) : nullptr;
  }
  std::scoped_lock lock(up.mutex);
  if (up.chunk) {
    offset = (up.chunk->used + alignment - 1) / alignment * alignment;
  }
  if (!up.chunk || offset + size > up.chunk->size) {
    offset = 0;
    if (!up.spare.empty()) {
      up.chunk = std::move(up.spare.back());
      up.spare.pop_back();
    } else {
      auto chunk = create_chunk(upload_chunk);
      if (!chunk) {
        return nullptr;
      }
      up.chunk = std::make_shared<UploadChunk>(std::move(*chunk));
    }
  }
  up.chunk->used = offset + size;
  return up.chunk;
}

Result<void> DeviceState::flush_uploads_locked()
{
  auto &up = uploader;
  if (!up.open.commands.list) {
    return {};
  }
  auto closed = checked(up.open.commands.list->Close());
  if (closed) {
    if (tile_value) {
      // Tiles get their memory on the graphics queue, and must have it before anything is copied there.
      up.queue.queue->Wait(tile_fence.Get(), tile_value);
    }
    ID3D12CommandList *lists[] = {up.open.commands.list.Get()};
    up.queue.queue->ExecuteCommandLists(1, lists);
  }
  up.open.value = ++up.queue.last;
  auto signalled = checked(up.queue.queue->Signal(up.queue.fence.Get(), up.open.value));
  up.running.push_back(std::move(up.open));
  up.open = {};
  up.open_bytes = 0;
  return closed ? signalled : closed;
}

Result<u64> DeviceState::flush_uploads()
{
  std::scoped_lock lock(uploader.mutex);
  if (auto flushed = flush_uploads_locked(); !flushed) {
    return fail(flushed.error());
  }
  return uploader.queue.last;
}

void DeviceState::discard(Texture texture)
{
  TextureObject object;
  if (!textures.remove(texture, object)) {
    return;
  }
  auto descriptors = std::move(object.storage);
  if (object.sampled != no_index) {
    descriptors.push_back(object.sampled);
  }
  for (auto &view : object.views) {
    descriptors.push_back(view.index);
  }
  std::vector<Tile> tiles;
  if (object.sparse) {
    tiles = std::move(object.sparse->packed);
    for (auto &entry : object.sparse->tiles) {
      tiles.push_back(entry.second);
    }
  }
  retire({
    .object = object.resource,
    .allocation = object.allocation,
    .descriptors = std::move(descriptors),
    .tiles = std::move(tiles),
  });
}

void DeviceState::discard(Buffer buffer)
{
  BufferObject object;
  if (!buffers.remove(buffer, object)) {
    return;
  }
  std::vector<u32> descriptors;
  for (auto index : {object.sampled, object.storage}) {
    if (index != no_index) {
      descriptors.push_back(index);
    }
  }
  retire({.object = object.resource, .allocation = object.allocation, .descriptors = std::move(descriptors)});
}

} // namespace detail

Result<Texture> Device::create_texture(const TextureDesc &wanted)
{
  auto &format = detail::native_format(wanted.format);
  detail::TextureObject object;
  object.desc = wanted;
  auto &desc = object.desc;
  bool volume = desc.kind == TextureKind::volume;
  auto full = full_mip_count(desc.width, desc.height, volume ? desc.depth : 1);
  if (!desc.mips) {
    desc.mips = full;
  }
  desc.target = desc.target || format.info.depth;
  bool valid = format.info.bytes && desc.width && desc.height && desc.depth && desc.layers && desc.samples &&
    desc.mips <= full && (volume || desc.depth == 1) && (!volume || desc.layers == 1) &&
    (desc.kind != TextureKind::cube || desc.layers % 6 == 0) &&
    (!desc.storage || (format.storage != DXGI_FORMAT_UNKNOWN && desc.samples == 1));
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  if (desc.sparse && !state_->capabilities.sparse_textures) {
    return fail(Errc::unsupported_feature);
  }

  auto native = desc.storage || format.info.depth ? format.typeless : format.view;
  D3D12_RESOURCE_DESC resource{
    .Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D,
    .Width = desc.width,
    .Height = desc.height,
    .DepthOrArraySize = static_cast<UINT16>(volume ? desc.depth : desc.layers),
    .MipLevels = static_cast<UINT16>(desc.mips),
    .Format = native,
    .SampleDesc = {desc.samples, 0},
  };
  D3D12_CLEAR_VALUE clear{};
  if (format.info.depth) {
    resource.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    clear.Format = format.depth;
    clear.DepthStencil = {desc.clear_depth, 0};
  } else if (desc.target) {
    resource.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    clear.Format = format.view;
    std::ranges::copy(desc.clear_color, clear.Color);
  }
  if (desc.storage) {
    resource.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  }
  auto *clear_value = desc.target ? &clear : nullptr;
  constexpr auto state = D3D12_RESOURCE_STATE_COMMON;
  HRESULT made = S_OK;
  if (desc.sparse) {
    resource.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
    if (!desc.target) {
      resource.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
      object.simultaneous = true;
    }
    made = state_->device->CreateReservedResource(&resource, state, clear_value, IID_PPV_ARGS(&object.resource));
  } else {
    // Memory of its own lets the driver compress targets best, and saves having to clear them first.
    bool alone = desc.target || desc.evictable;
    auto flags = alone ? D3D12MA::ALLOCATION_FLAG_COMMITTED : D3D12MA::ALLOCATION_FLAG_NONE;
    D3D12MA::ALLOCATION_DESC memory{.Flags = flags, .HeapType = D3D12_HEAP_TYPE_DEFAULT};
    made = state_->allocator->CreateResource(
      &memory,
      &resource,
      state,
      clear_value,
      &object.allocation,
      IID_PPV_ARGS(&object.resource));
  }
  if (auto result = state_->checked(made); !result) {
    return fail(result.error());
  }
  if (desc.sparse) {
    if (auto mapped = state_->set_up_sparse(object); !mapped) {
      return fail(mapped.error());
    }
  }
  return state_->add_texture(std::move(object));
}

Result<Buffer> Device::create_buffer(const BufferDesc &wanted)
{
  detail::BufferObject object;
  object.desc = wanted;
  auto &desc = object.desc;
  bool gpu = desc.memory == Memory::gpu;
  if (!desc.size || desc.stride % 4 || (desc.storage && !gpu)) {
    return fail(Errc::invalid_argument);
  }
  D3D12_RESOURCE_DESC resource{
    .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
    // Raw views count in steps of four bytes.
    .Width = (desc.size + 3) / 4 * 4,
    .Height = 1,
    .DepthOrArraySize = 1,
    .MipLevels = 1,
    .SampleDesc = {1, 0},
    .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    .Flags = desc.storage ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE,
  };
  auto heap = D3D12_HEAP_TYPE_DEFAULT;
  auto state = D3D12_RESOURCE_STATE_COMMON;
  if (desc.memory == Memory::upload) {
    heap = D3D12_HEAP_TYPE_UPLOAD;
    state = D3D12_RESOURCE_STATE_GENERIC_READ;
  } else if (desc.memory == Memory::readback) {
    heap = D3D12_HEAP_TYPE_READBACK;
    state = D3D12_RESOURCE_STATE_COPY_DEST;
  }
  auto flags = desc.evictable ? D3D12MA::ALLOCATION_FLAG_COMMITTED : D3D12MA::ALLOCATION_FLAG_NONE;
  D3D12MA::ALLOCATION_DESC memory{.Flags = flags, .HeapType = heap};
  auto made = state_->allocator->CreateResource(
    &memory,
    &resource,
    state,
    nullptr,
    &object.allocation,
    IID_PPV_ARGS(&object.resource));
  if (auto result = state_->checked(made); !result) {
    return fail(result.error());
  }
  object.resource->SetName(detail::wide(desc.name).c_str());
  object.address = object.resource->GetGPUVirtualAddress();
  if (!gpu) {
    void *data = nullptr;
    if (auto mapped = state_->checked(object.resource->Map(0, nullptr, &data)); !mapped) {
      return fail(mapped.error());
    }
    object.mapped = static_cast<std::byte *>(data);
  }
  if (desc.memory != Memory::readback) {
    object.sampled = state_->make_buffer_view(object.resource.Get(), 0, resource.Width, desc.stride, false);
  }
  if (desc.storage) {
    object.storage = state_->make_buffer_view(object.resource.Get(), 0, resource.Width, desc.stride, true);
  }
  auto handle = state_->buffers.add(std::move(object));
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  return handle;
}

void Device::destroy(Texture texture)
{
  state_->discard(texture);
}

void Device::destroy(Buffer buffer)
{
  state_->discard(buffer);
}

Result<void> Device::upload(Buffer buffer, std::span<const std::byte> data, u64 offset)
{
  auto &object = state_->buffer(buffer);
  if (data.empty()) {
    return {};
  }
  if (offset + data.size() > object.desc.size || object.desc.memory == Memory::readback) {
    return fail(Errc::invalid_argument);
  }
  if (object.mapped) {
    std::memcpy(object.mapped + offset, data.data(), data.size());
    return {};
  }
  u64 from = 0;
  auto chunk = state_->reserve_upload(data.size(), from);
  if (!chunk) {
    return fail(Errc::out_of_memory);
  }
  std::memcpy(chunk->data + from, data.data(), data.size());
  auto *source = chunk->allocation->GetResource();
  return state_->record_upload(std::move(chunk), data.size(), [&](ID3D12GraphicsCommandList *list) {
    list->CopyBufferRegion(object.resource.Get(), offset, source, from, data.size());
  });
}

Result<void> Device::upload(
  Texture texture,
  std::span<const std::byte> data,
  const TextureRegion &region,
  u32 row_pitch)
{
  auto &object = state_->texture(texture);
  detail::TextureCopy copy;
  if (!copy.plan(object.desc, region, data.size(), row_pitch) || object.desc.samples > 1) {
    return fail(Errc::invalid_argument);
  }
  auto index = copy.region.mip + copy.region.layer * object.desc.mips;
  detail::require(
    object.states[index] == D3D12_RESOURCE_STATE_COMMON,
    "upload() may only fill what no pass has used yet. Use a CopyPass instead");
  u64 from = 0;
  auto chunk = state_->reserve_upload(copy.size, from);
  if (!chunk) {
    return fail(Errc::out_of_memory);
  }
  copy.write(chunk->data + from, data);
  auto *source = chunk->allocation->GetResource();
  return state_->record_upload(std::move(chunk), copy.size, [&](ID3D12GraphicsCommandList *list) {
    copy.record(list, object.resource.Get(), index, source, from);
  });
}

bool Device::uploads_finished() const
{
  auto last = state_->flush_uploads();
  return !last || state_->uploader.queue.completed() >= *last;
}

const TextureDesc &Device::description(Texture texture) const
{
  return state_->texture(texture).desc;
}

const BufferDesc &Device::description(Buffer buffer) const
{
  return state_->buffer(buffer).desc;
}

std::span<std::byte> Device::mapped(Buffer buffer) const
{
  auto &object = state_->buffer(buffer);
  detail::require(object.mapped, "Only buffers in Memory::upload and Memory::readback can be mapped");
  return {object.mapped, object.desc.size};
}

u64 Device::address(Buffer buffer) const
{
  return state_->buffer(buffer).address;
}

u32 Device::sampled(Texture texture) const
{
  auto &object = state_->texture(texture);
  auto shown = std::atomic_ref(object.shown).load(std::memory_order_acquire);
  return shown == no_index ? object.sampled : shown;
}

u32 Device::sampled(Buffer buffer) const
{
  return state_->buffer(buffer).sampled;
}

namespace {

u32 range_view(detail::DeviceState &state, Texture texture, const TextureRange &range, bool stencil)
{
  auto &object = state.texture(texture);
  {
    std::scoped_lock lock(state.view_mutex);
    for (auto &view : object.views) {
      if (view.range == range && view.stencil == stencil) {
        return view.index;
      }
    }
  }
  auto &desc = object.desc;
  bool inside = range.mip < desc.mips && range.layer < desc.layers;
  detail::require(inside, "This mip level or layer does not exist");
  auto index = state.make_sampled(object.resource.Get(), desc, range, stencil);
  std::scoped_lock lock(state.view_mutex);
  object.views.push_back({range, stencil, index});
  return index;
}

} // namespace

u32 Device::sampled(Texture texture, const TextureRange &range)
{
  return range == TextureRange{} ? state_->texture(texture).sampled : range_view(*state_, texture, range, false);
}

void Device::show_from(Texture texture, u32 mip)
{
  auto shown = mip ? range_view(*state_, texture, {.mip = mip}, false) : no_index;
  std::atomic_ref(state_->texture(texture).shown).store(shown, std::memory_order_release);
}

u32 Device::sampled_stencil(Texture texture)
{
  bool stencil = format_info(state_->texture(texture).desc.format).stencil;
  detail::require(stencil, "This format has no stencil");
  return range_view(*state_, texture, {}, true);
}

u32 Device::storage(Texture texture, u32 mip) const
{
  auto &object = state_->texture(texture);
  detail::require(mip < object.storage.size(), "This texture was not created with storage, or has no such mip level");
  return object.storage[mip];
}

u32 Device::storage(Buffer buffer) const
{
  auto index = state_->buffer(buffer).storage;
  detail::require(index != no_index, "This buffer was not created with storage");
  return index;
}

u32 Device::sampler(const SamplerDesc &desc)
{
  std::scoped_lock lock(state_->view_mutex);
  auto &known = state_->sampler_descs;
  auto found = std::ranges::find(known, desc);
  auto index = static_cast<u32>(found - known.begin());
  if (found != known.end()) {
    return index;
  }
  detail::require(index < detail::sampler_limit, "More than 2048 different samplers");
  known.push_back(desc);
  bool compare = desc.compare != Compare::never;
  auto wrap = detail::address_mode(desc.wrap);
  D3D12_SAMPLER_DESC sampler{
    .Filter = detail::filter_mode(desc.filter, compare),
    .AddressU = wrap,
    .AddressV = wrap,
    .AddressW = wrap,
    .MipLODBias = desc.mip_bias,
    .MaxAnisotropy = std::clamp(desc.anisotropy, 1u, 16u),
    .ComparisonFunc = compare ? detail::native_compare(desc.compare) : D3D12_COMPARISON_FUNC_NONE,
    .MinLOD = desc.minimum_mip,
    .MaxLOD = desc.maximum_mip,
  };
  auto handle = state_->samplers->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += static_cast<std::size_t>(index) * state_->sampler_size;
  state_->device->CreateSampler(&sampler, handle);
  return index;
}

} // namespace dazzle
