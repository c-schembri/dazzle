#include "state.hpp"
#include <algorithm>

namespace dazzle {

namespace detail {

namespace {

// Enough for multisampled textures, which need the largest steps.
constexpr u64 heap_alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
constexpr u64 heap_size = 64ull << 20;
constexpr u64 kept_frames = 16;

u64 align(u64 value, u64 alignment)
{
  return (value + alignment - 1) / alignment * alignment;
}

bool same_shape(const TextureDesc &a, const TextureDesc &b)
{
  return a.kind == b.kind && a.format == b.format && a.width == b.width && a.height == b.height && a.depth == b.depth &&
    a.layers == b.layers && a.mips == b.mips && a.samples == b.samples && a.target == b.target &&
    a.storage == b.storage && a.clear_color == b.clear_color && a.clear_depth == b.clear_depth;
}

void add_hole(TemporaryHeap &heap, TemporaryHeap::Hole hole)
{
  auto &holes = heap.holes;
  auto next = std::ranges::lower_bound(holes, hole.offset, {}, &TemporaryHeap::Hole::offset);
  auto merge = [&](const TemporaryHeap::Hole &other) {
    hole.offset = std::min(hole.offset, other.offset);
    hole.size += other.size;
    for (u32 i = 0; i < queue_count; ++i) {
      hole.used.on[i] = std::max(hole.used.on[i], other.used.on[i]);
    }
  };
  if (next != holes.end() && hole.offset + hole.size == next->offset) {
    merge(*next);
    next = holes.erase(next);
  }
  if (next != holes.begin() && std::prev(next)->offset + std::prev(next)->size == hole.offset) {
    merge(*std::prev(next));
    next = holes.erase(std::prev(next));
  }
  holes.insert(next, hole);
}

} // namespace

Result<Texture> FrameState::temporary(const TextureDesc &wanted)
{
  auto desc = wanted;
  auto &format = native_format(desc.format);
  desc.target = desc.target || format.info.depth;
  auto full = full_mip_count(desc.width, desc.height);
  if (!desc.mips) {
    desc.mips = full;
  }
  bool valid = desc.kind != TextureKind::volume && !desc.sparse && format.info.bytes && desc.width && desc.height &&
    desc.depth == 1 && desc.layers && desc.samples && desc.mips <= full &&
    (!desc.storage || (format.storage != DXGI_FORMAT_UNKNOWN && desc.samples == 1));
  if (!valid) {
    return fail(Errc::invalid_argument);
  }

  D3D12_RESOURCE_DESC resource{
    .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
    .Width = desc.width,
    .Height = desc.height,
    .DepthOrArraySize = static_cast<UINT16>(desc.layers),
    .MipLevels = static_cast<UINT16>(desc.mips),
    .Format = desc.storage || format.info.depth ? format.typeless : format.view,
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
  auto needed = device.device->GetResourceAllocationInfo(0, 1, &resource);
  if (needed.SizeInBytes == ~0ull) {
    return fail(Errc::invalid_argument);
  }

  // The first hole that is large enough.
  TemporaryMemory memory{.size = needed.SizeInBytes};
  Batches used;
  auto find_hole = [&] {
    for (u32 i = 0; i < device.heaps.size(); ++i) {
      auto &heap = device.heaps[i];
      if (!heap.heap || heap.targets != desc.target) {
        continue;
      }
      for (auto hole = heap.holes.begin(); hole != heap.holes.end(); ++hole) {
        auto offset = align(hole->offset, needed.Alignment);
        auto end = hole->offset + hole->size;
        if (offset + memory.size > end) {
          continue;
        }
        memory.heap = i;
        memory.offset = offset;
        used = hole->used;
        auto before = offset - hole->offset;
        auto after = end - offset - memory.size;
        auto old = *hole;
        hole = heap.holes.erase(hole);
        if (after) {
          hole = heap.holes.insert(hole, {offset + memory.size, after, old.used});
        }
        if (before) {
          heap.holes.insert(hole, {old.offset, before, old.used});
        }
        return true;
      }
    }
    return false;
  };
  if (!find_hole()) {
    auto size = align(std::max(heap_size, memory.size), heap_alignment);
    D3D12_HEAP_DESC heap_desc{
      .SizeInBytes = size,
      .Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT},
      .Alignment = heap_alignment,
      .Flags = desc.target ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES,
    };
    TemporaryHeap heap{.targets = desc.target, .size = size, .holes = {{0, size, {}}}};
    if (auto made = device.checked(device.device->CreateHeap(&heap_desc, IID_PPV_ARGS(&heap.heap))); !made) {
      return fail(made.error());
    }
    heap.heap->SetName(L"Temporary textures");
    auto empty = std::ranges::find_if(device.heaps, [](const TemporaryHeap &old) {
      return !old.heap;
    });
    if (empty != device.heaps.end()) {
      *empty = std::move(heap);
    } else {
      device.heaps.push_back(std::move(heap));
    }
    (void)find_hole();
  }

  Texture handle;
  for (auto &cached : device.temporaries) {
    auto &object = device.texture(cached.texture);
    if (object.temporary.heap == memory.heap && object.temporary.offset == memory.offset &&
      same_shape(object.desc, desc)) {
      handle = cached.texture;
      cached.last_frame = slot.number;
      break;
    }
  }
  if (!handle) {
    TextureObject object;
    object.desc = desc;
    auto made = device.checked(device.device->CreatePlacedResource(
      device.heaps[memory.heap].heap.Get(),
      memory.offset,
      &resource,
      D3D12_RESOURCE_STATE_COMMON,
      desc.target ? &clear : nullptr,
      IID_PPV_ARGS(&object.resource)));
    auto added = made ? device.add_texture(std::move(object)) : Result<Texture>(fail(made.error()));
    if (!added) {
      add_hole(device.heaps[memory.heap], {memory.offset, memory.size, used});
      return added;
    }
    handle = *added;
    device.temporaries.push_back({handle, slot.number});
  }
  auto &object = device.texture(handle);
  object.temporary = memory;
  object.aliased = true;
  // Whoever had the memory before must be done with it.
  object.used = used;
  object.written = used;
  temporaries.push_back(handle);
  return handle;
}

void FrameState::release(Texture handle)
{
  auto &object = device.texture(handle);
  std::erase(temporaries, handle);
  auto &memory = object.temporary;
  add_hole(device.heaps[memory.heap], {memory.offset, memory.size, object.used});
}

void DeviceState::trim_temporaries()
{
  std::vector<bool> needed(heaps.size());
  std::erase_if(temporaries, [&](const CachedTemporary &cached) {
    auto &object = texture(cached.texture);
    if (cached.last_frame + kept_frames >= frame) {
      needed[object.temporary.heap] = true;
      return false;
    }
    TextureObject old;
    textures.remove(cached.texture, old);
    auto descriptors = std::move(old.storage);
    descriptors.push_back(old.sampled);
    for (auto &view : old.views) {
      descriptors.push_back(view.index);
    }
    retire({.object = old.resource, .descriptors = std::move(descriptors)});
    return true;
  });
  for (std::size_t i = 0; i < heaps.size(); ++i) {
    if (!needed[i] && heaps[i].heap) {
      retire({.object = heaps[i].heap});
      heaps[i] = {};
    }
  }
}

} // namespace detail

Result<Texture> Frame::temporary(const TextureDesc &desc)
{
  return state_->temporary(desc);
}

void Frame::release(Texture temporary)
{
  detail::require(
    std::ranges::find(state_->temporaries, temporary) != state_->temporaries.end(),
    "Only temporaries of this frame can be released, and only once");
  state_->release(temporary);
}

} // namespace dazzle
