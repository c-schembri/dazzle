#include "copy.hpp"
#include "state.hpp"
#include <algorithm>

namespace dazzle {

namespace detail {

namespace {

constexpr u64 frame_chunk = 4ull << 20;

// States that the compute queue knows. It cannot even leave any other.
constexpr u32 compute_states = D3D12_RESOURCE_STATE_UNORDERED_ACCESS | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
  D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT |
  D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;

D3D12_RESOURCE_STATES native_access(Access access, QueueKind queue)
{
  switch (access) {
  case Access::sampled:
    return queue == graphics_queue ? D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE
                                   : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  case Access::storage:
    return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  case Access::copy_source:
    return D3D12_RESOURCE_STATE_COPY_SOURCE;
  case Access::copy_destination:
    return D3D12_RESOURCE_STATE_COPY_DEST;
  case Access::resolve_source:
    return D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
  case Access::resolve_destination:
    return D3D12_RESOURCE_STATE_RESOLVE_DEST;
  case Access::indirect:
    return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
  case Access::vertices:
    return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
  case Access::indices:
    return D3D12_RESOURCE_STATE_INDEX_BUFFER;
  case Access::depth_read:
    return D3D12_RESOURCE_STATE_DEPTH_READ;
  case Access::shading_rate:
    return D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
  case Access::rays:
    return D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
  }
  return D3D12_RESOURCE_STATE_COMMON;
}

D3D12_RESOURCE_BARRIER storage_barrier(ID3D12Resource *resource)
{
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
  barrier.UAV.pResource = resource;
  return barrier;
}

enum class Change {
  none,
  storage,
  transition,
};

Change change_between(D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
  if (from == to) {
    return to == D3D12_RESOURCE_STATE_UNORDERED_ACCESS ? Change::storage : Change::none;
  }
  // Already readable in every way that is needed.
  bool covered = to != D3D12_RESOURCE_STATE_COMMON && !is_writing(from) && (from & to) == to;
  return covered ? Change::none : Change::transition;
}

void texture_barriers(const TextureObject &texture, std::vector<D3D12_RESOURCE_BARRIER> &out)
{
  auto &from = texture.states;
  auto &to = texture.needed;
  auto planes = format_info(texture.desc.format).stencil ? 2u : 1u;
  auto count = static_cast<u32>(from.size());
  auto differs = [&](auto &states) {
    return std::ranges::any_of(states, [&](auto state) {
      return state != states.front();
    });
  };
  bool whole = !differs(from) && !differs(to);
  bool storage = false;
  for (u32 i = 0; i < (whole ? 1 : count); ++i) {
    if (to[i] == no_state) {
      continue;
    }
    auto change = change_between(from[i], to[i]);
    storage |= change == Change::storage;
    if (change != Change::transition) {
      continue;
    }
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    for (u32 plane = 0; plane < (whole ? 1 : planes); ++plane) {
      u32 index = whole ? D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES : i + plane * count;
      barrier.Transition = {texture.resource.Get(), index, from[i], to[i]};
      out.push_back(barrier);
    }
  }
  if (storage) {
    out.push_back(storage_barrier(texture.resource.Get()));
  }
}

struct TextureChanges {
  bool any = false;
  /// Only the graphics queue can make one of them.
  bool graphics = false;
};

TextureChanges texture_changes(const TextureObject &texture)
{
  TextureChanges changes{.any = texture.aliased};
  for (std::size_t i = 0; i < texture.states.size(); ++i) {
    auto from = texture.states[i];
    auto to = texture.needed[i];
    if (to == no_state) {
      continue;
    }
    bool moves = change_between(from, to) == Change::transition;
    changes.any |= moves || is_writing(to);
    changes.graphics |= moves && ((from | to) & ~compute_states);
  }
  return changes;
}

void settle(TextureObject &texture)
{
  for (std::size_t i = 0; i < texture.states.size(); ++i) {
    auto &needed = texture.needed[i];
    if (needed != no_state && change_between(texture.states[i], needed) != Change::none) {
      texture.states[i] = needed;
    }
    needed = no_state;
  }
  texture.aliased = false;
}

} // namespace

bool is_writing(D3D12_RESOURCE_STATES state)
{
  constexpr u32 writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
    D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_RESOLVE_DEST;
  return (state & writes) != 0;
}

void FrameState::begin()
{
  pass_count = 0;
  batch_count = 0;
  std::ranges::fill(open, no_place);
  std::ranges::fill(waited, 0ull);
  presents.clear();
  temporaries.clear();
}

PassState &FrameState::create_pass(std::string_view name, QueueKind queue)
{
  if (pass_count == passes.size()) {
    passes.push_back(std::make_unique<PassState>());
  }
  auto &pass = *passes[pass_count++];
  pass.begin(*this, name, queue);

  auto &lists = slot.lists[queue];
  auto index = slot.lists_used[queue]++;
  Result<void> made;
  if (index == lists.size()) {
    CommandList commands;
    auto type = queue == graphics_queue ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE;
    made = device.checked(device.device->CreateCommandAllocator(type, IID_PPV_ARGS(&commands.allocator)));
    if (made) {
      made = device.checked(
        device.device->CreateCommandList(0, type, commands.allocator.Get(), nullptr, IID_PPV_ARGS(&commands.list)));
    }
    lists.push_back(std::move(commands));
  } else if (lists[index].list) {
    made = device.checked(lists[index].allocator->Reset());
    if (made) {
      made = device.checked(lists[index].list->Reset(lists[index].allocator.Get(), nullptr));
    }
  }
  pass.list = lists[index].list.Get();
  if (!made || !pass.list) {
    // The device is gone. Passes quietly record nothing and submit() reports it.
    pass.list = nullptr;
    return pass;
  }
  if (auto &known = lists[index].name; known != name) {
    known = name;
    pass.list->SetName(wide(name).c_str());
  }
  ID3D12DescriptorHeap *heaps[] = {device.views.Get(), device.samplers.Get()};
  pass.list->SetDescriptorHeaps(2, heaps);
  pass.list->SetComputeRootSignature(device.root.Get());
  if (queue == graphics_queue) {
    pass.list->SetGraphicsRootSignature(device.root.Get());
  }
  return pass;
}

void FrameState::need(TextureObject &texture, const TextureRange &range, D3D12_RESOURCE_STATES state)
{
  auto &desc = texture.desc;
  require(range.mip < desc.mips && range.layer < desc.layers, "A pass uses a mip level or layer that does not exist");
  if (texture.pass != device.pass) {
    texture.pass = device.pass;
    used_textures.push_back(&texture);
  }
  auto last_mip = range.mips == all ? desc.mips : std::min(desc.mips, range.mip + range.mips);
  auto last_layer = range.layers == all ? desc.layers : std::min(desc.layers, range.layer + range.layers);
  for (u32 layer = range.layer; layer < last_layer; ++layer) {
    for (u32 mip = range.mip; mip < last_mip; ++mip) {
      auto &needed = texture.needed[mip + layer * desc.mips];
      if (needed == no_state) {
        needed = state;
        continue;
      }
      bool compatible = needed == state || (!is_writing(needed) && !is_writing(state));
      require(compatible, "A pass writes part of a texture that it also uses in another way");
      needed |= state;
    }
  }
}

void FrameState::need(BufferObject &buffer, D3D12_RESOURCE_STATES state)
{
  if (buffer.pass != device.pass) {
    buffer.pass = device.pass;
    used_buffers.push_back(&buffer);
  }
  if (buffer.needed == no_state) {
    buffer.needed = state;
    return;
  }
  bool compatible = buffer.needed == state || (!is_writing(buffer.needed) && !is_writing(state));
  require(compatible, "A pass writes a buffer that it also uses in another way");
  buffer.needed |= state;
}

void FrameState::need(std::span<const Use> uses, QueueKind queue)
{
  for (auto &use : uses) {
    auto state = native_access(use.access, queue);
    bool allowed = queue == graphics_queue || !(state & ~compute_states);
    require(allowed, "An async compute pass cannot use something in this way");
    if (use.texture) {
      need(device.texture(use.texture), use.range, state);
    } else {
      need(device.buffer(use.buffer), state);
    }
  }
}

void FrameState::forget_uses()
{
  for (auto *texture : used_textures) {
    std::ranges::fill(texture->needed, no_state);
  }
  for (auto *buffer : used_buffers) {
    buffer->needed = no_state;
  }
  used_textures.clear();
  used_buffers.clear();
  ++device.pass;
}

void FrameState::put_in_batch(PassState &pass, u64 wait)
{
  auto queue = pass.queue;
  auto other = queue == graphics_queue ? compute_queue : graphics_queue;
  bool waits = wait > waited[queue] && wait > device.queues[other].completed();
  if (waits) {
    // End the batch that this one waits for, so that its number is signalled before anything else happens there.
    if (open[other] != no_place && batches[open[other]].number == wait) {
      open[other] = no_place;
    }
    open[queue] = no_place;
    waited[queue] = wait;
  }
  if (open[queue] == no_place) {
    open[queue] = static_cast<u32>(batch_count);
    if (batch_count == batches.size()) {
      batches.emplace_back();
    }
    auto &fresh = batches[batch_count++];
    fresh.queue = queue;
    fresh.number = ++device.queues[queue].last;
    fresh.wait = waits ? wait : 0;
    fresh.passes.clear();
  }
  auto &batch = batches[open[queue]];
  batch.passes.push_back(&pass);
  pass.batch = batch.number;
}

PassState &FrameState::place(std::string_view name, QueueKind queue, bool timed)
{
  auto other = queue == graphics_queue ? compute_queue : graphics_queue;
  barriers.clear();
  auto alias = [&](TextureObject &texture) {
    if (texture.aliased) {
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING};
      barrier.Aliasing.pResourceAfter = texture.resource.Get();
      barriers.push_back(barrier);
    }
  };

  u64 wait = 0;
  if (queue == compute_queue) {
    // What only the graphics queue can do happens there first, in a pass of its own.
    fixes.clear();
    u64 fix_wait = 0;
    for (auto *texture : used_textures) {
      if (texture_changes(*texture).graphics) {
        fixes.push_back(texture);
        fix_wait = std::max(fix_wait, texture->used.on[compute_queue]);
        alias(*texture);
        texture_barriers(*texture, barriers);
      }
    }
    if (!fixes.empty()) {
      auto &fix = create_pass("Hand over to async compute", graphics_queue);
      put_in_batch(fix, fix_wait);
      if (fix.list) {
        fix.list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
      }
      fix.finish();
      for (auto *texture : fixes) {
        for (std::size_t i = 0; i < texture->states.size(); ++i) {
          if (texture->needed[i] != no_state) {
            texture->states[i] = texture->needed[i];
          }
        }
        texture->aliased = false;
        texture->used.on[graphics_queue] = fix.batch;
        texture->written.on[graphics_queue] = fix.batch;
      }
      wait = fix.batch;
      barriers.clear();
    }
  }

  for (auto *texture : used_textures) {
    auto &past = texture_changes(*texture).any ? texture->used : texture->written;
    wait = std::max(wait, past.on[other]);
  }
  for (auto *buffer : used_buffers) {
    auto &past = is_writing(buffer->needed) ? buffer->used : buffer->written;
    wait = std::max(wait, past.on[other]);
  }
  auto &pass = create_pass(name, queue);
  put_in_batch(pass, wait);

  for (auto *texture : used_textures) {
    alias(*texture);
  }
  for (auto *texture : used_textures) {
    texture_barriers(*texture, barriers);
    texture->used.on[queue] = pass.batch;
    if (texture_changes(*texture).any) {
      texture->written.on[queue] = pass.batch;
    }
    if (texture->simultaneous) {
      // Nothing is left behind, so the next pass starts from the common state again.
      for (std::size_t i = 0; i < texture->states.size(); ++i) {
        auto needed = texture->needed[i];
        if (needed != no_state && needed != D3D12_RESOURCE_STATE_COMMON) {
          D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
          barrier.Transition = {texture->resource.Get(), static_cast<UINT>(i), needed, D3D12_RESOURCE_STATE_COMMON};
          pass.after.push_back(barrier);
        }
      }
      std::ranges::fill(texture->needed, no_state);
      continue;
    }
    settle(*texture);
  }
  for (auto *buffer : used_buffers) {
    auto needed = std::exchange(buffer->needed, no_state);
    bool fixed = buffer->acceleration || buffer->desc.memory != Memory::gpu;
    auto &state = buffer->states[queue];
    if (!fixed) {
      if (buffer->state_batch[queue] != pass.batch) {
        // Back to common after each batch, from where the first use needs no barrier. Earlier shader writes still do.
        buffer->state_batch[queue] = pass.batch;
        if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
          barriers.push_back(storage_barrier(buffer->resource.Get()));
        }
        state = needed;
      } else if (state == D3D12_RESOURCE_STATE_COMMON) {
        state = needed;
      } else {
        auto change = change_between(state, needed);
        if (change == Change::storage) {
          barriers.push_back(storage_barrier(buffer->resource.Get()));
        } else if (change == Change::transition) {
          D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
          barrier.Transition = {buffer->resource.Get(), 0, state, needed};
          barriers.push_back(barrier);
          state = needed;
        }
      }
    } else if (buffer->acceleration) {
      barriers.push_back(storage_barrier(buffer->resource.Get()));
    }
    buffer->used.on[queue] = pass.batch;
    if (is_writing(needed)) {
      buffer->written.on[queue] = pass.batch;
    }
  }
  used_textures.clear();
  used_buffers.clear();
  ++device.pass;

  if (!pass.list) {
    return pass;
  }
  if (timed && slot.pass_count < timing_limit) {
    pass.timed = true;
    pass.timing = static_cast<u32>(slot.pass_count++);
    if (pass.timing == slot.passes.size()) {
      slot.passes.emplace_back();
    }
    auto &measured = slot.passes[pass.timing];
    measured.name = pass.name;
    measured.queue = queue;
    measured.query = pass.timing * 2;
    measured.cpu_ms = 0;
    pass.list->EndQuery(slot.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, pass.timing * 2);
  }
  if (!barriers.empty()) {
    pass.list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
  }
  return pass;
}

FrameMemory FrameState::allocate(std::size_t size, std::size_t alignment)
{
  std::scoped_lock lock(slot.memory_mutex);
  auto place_in = [&](UploadChunk &chunk) -> FrameMemory {
    auto offset = (chunk.used + alignment - 1) / alignment * alignment;
    if (offset + size > chunk.size) {
      return {};
    }
    chunk.used = offset + size;
    return {{chunk.data + offset, size}, chunk.address + offset};
  };
  // The newest chunks have room, if any does.
  for (auto chunk = slot.chunks.rbegin(); chunk != slot.chunks.rend() && chunk - slot.chunks.rbegin() < 4; ++chunk) {
    if (auto memory = place_in(*chunk); memory.address) {
      return memory;
    }
  }
  auto chunk = device.create_chunk(std::max<u64>(frame_chunk, size));
  require(chunk.has_value(), "There is no memory left for the data of a frame");
  slot.chunks.push_back(std::move(*chunk));
  return place_in(slot.chunks.back());
}

std::pair<ID3D12Resource *, u64> FrameState::locate(const FrameMemory &memory)
{
  std::scoped_lock lock(slot.memory_mutex);
  for (auto &chunk : slot.chunks) {
    if (memory.address >= chunk.address && memory.address < chunk.address + chunk.size) {
      return {chunk.allocation->GetResource(), memory.address - chunk.address};
    }
  }
  return {};
}

Result<void> FrameState::submit()
{
  while (!temporaries.empty()) {
    release(temporaries.back());
  }
  bool presents_something = false;
  for (auto *presenter : presents) {
    if (auto texture = presenter->current()) {
      need(device.texture(texture), {}, D3D12_RESOURCE_STATE_PRESENT);
      for (auto overlay : presenter->overlays()) {
        need(device.texture(overlay), {}, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
      }
      presents_something = true;
    }
  }
  if (presents_something) {
    place("Present", graphics_queue, false).finish();
  }
  for (auto &pass : made()) {
    require(pass->ended, "A Pass still existed when its frame was submitted");
  }

  auto uploaded = device.flush_uploads();
  Result<void> result = uploaded ? Result<void>{} : fail(uploaded.error());
  bool wait_for_upload[queue_count];
  std::ranges::fill(wait_for_upload, uploaded && device.uploader.queue.completed() < *uploaded);
  for (std::size_t i = 0; i < batch_count; ++i) {
    auto &batch = batches[i];
    auto &queue = device.queues[batch.queue];
    auto &other = device.queues[batch.queue == graphics_queue ? compute_queue : graphics_queue];
    if (std::exchange(wait_for_upload[batch.queue], false)) {
      queue.queue->Wait(device.uploader.queue.fence.Get(), *uploaded);
    }
    if (batch.wait) {
      queue.queue->Wait(other.fence.Get(), batch.wait);
    }
    submitted.clear();
    for (auto *pass : batch.passes) {
      if (pass->list) {
        submitted.push_back(pass->list);
      }
    }
    if (!submitted.empty()) {
      queue.queue->ExecuteCommandLists(static_cast<UINT>(submitted.size()), submitted.data());
    }
    if (auto signalled = device.checked(queue.queue->Signal(queue.fence.Get(), batch.number)); !signalled) {
      result = signalled;
    }
  }
  for (u32 i = 0; i < queue_count; ++i) {
    device.queues[i].queue->GetClockCalibration(&slot.gpu_clock[i], &slot.cpu_clock[i]);
    slot.finished_by.on[i] = device.queues[i].last;
  }
  {
    std::scoped_lock lock(device.retire_mutex);
    slot.pending = true;
  }
  for (auto *presenter : presents) {
    if (auto presented = presenter->present(); !presented) {
      result = presented;
    }
  }
  if (device.device->GetDeviceRemovedReason() != S_OK) {
    device.report_lost();
    return fail(Errc::device_lost);
  }
  return result;
}

void PassState::begin(FrameState &owner, std::string_view text, QueueKind where)
{
  frame = &owner;
  name = text;
  queue = where;
  list = nullptr;
  batch = 0;
  ended = false;
  ready = false;
  rays = nullptr;
  graph = nullptr;
  timed = false;
  timing = 0;
  started = time_ticks();
  cpu_ms = 0;
  after.clear();
  resolves.clear();
  local = {};
}

void PassState::finish()
{
  if (ended) {
    return;
  }
  if (list) {
    if (!after.empty()) {
      list->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
    }
    for (auto &resolve : resolves) {
      list->ResolveSubresource(resolve.destination, 0, resolve.source, resolve.source_index, resolve.format);
    }
    if (timed) {
      auto &slot = frame->slot;
      auto query = timing * 2;
      list->EndQuery(slot.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
      list->ResolveQueryData(
        slot.queries.Get(),
        D3D12_QUERY_TYPE_TIMESTAMP,
        query,
        2,
        slot.query_results->GetResource(),
        query * sizeof(u64));
      LARGE_INTEGER rate;
      QueryPerformanceFrequency(&rate);
      // Kept here for now, because the frame may be adding passes on another thread.
      cpu_ms = static_cast<f64>(time_ticks() - started) * 1000.0 / static_cast<f64>(rate.QuadPart);
    }
    (void)frame->device.checked(list->Close());
  }
  ended = true;
}

} // namespace detail

Result<Frame> Device::begin_frame()
{
  auto &state = *state_;
  detail::require(!state.frame_open, "Only one Frame can exist at a time");
  if (state.lost) {
    return fail(Errc::device_lost);
  }
  auto number = state.frame + 1;
  auto &slot = state.slots[number % state.options.frames_in_flight];
  for (u32 i = 0; i < detail::queue_count; ++i) {
    if (auto waited = state.wait_for(state.queues[i], slot.finished_by.on[i]); !waited) {
      return fail(waited.error());
    }
  }
  state.collect();
  if (state.device->GetDeviceRemovedReason() != S_OK) {
    state.report_lost();
    return fail(Errc::device_lost);
  }
  slot.number = number;
  slot.pass_count = 0;
  slot.color_count = 0;
  slot.depth_count = 0;
  for (auto &used : slot.lists_used) {
    used = 0;
  }
  state.free_views_now(slot.descriptors);
  slot.descriptors.clear();
  // Big chunks were made for one large request. Keep only ordinary ones.
  std::erase_if(slot.chunks, [](const detail::UploadChunk &chunk) {
    return chunk.size != detail::frame_chunk;
  });
  for (auto &chunk : slot.chunks) {
    chunk.used = 0;
  }
  state.frame = number;
  state.frame_open = true;
  ++state.pass;
  state.allocator->SetCurrentFrameIndex(static_cast<UINT>(number));
  state.trim_temporaries();
  if (!slot.frame) {
    slot.frame.reset(new detail::FrameState{state, slot});
  }
  slot.frame->begin();
  return Frame(slot.frame.get());
}

Result<void> Device::submit(Frame frame)
{
  detail::require(frame.state_ && &frame.state_->device == state_.get(), "This Frame belongs to another Device");
  return frame.finish();
}

Result<void> Frame::finish()
{
  auto *state = std::exchange(state_, nullptr);
  auto result = state->submit();
  // Only now has every pass reported how long it took to record.
  for (auto &pass : state->made()) {
    if (pass->timed) {
      state->slot.passes[pass->timing].cpu_ms = pass->cpu_ms;
    }
  }
  state->device.frame_open = false;
  return result;
}

Frame::Frame(Frame &&other) noexcept : state_(std::exchange(other.state_, nullptr))
{
}

Frame::~Frame()
{
  if (state_) {
    (void)finish();
  }
}

u64 Frame::number() const noexcept
{
  return state_->slot.number;
}

RenderPass Frame::render(const RenderPassDesc &desc)
{
  detail::PassState *pass = nullptr;
  state_->render(desc, {&pass, 1});
  return RenderPass(pass);
}

std::vector<RenderPass> Frame::render_parallel(const RenderPassDesc &desc, u32 pieces)
{
  std::vector<detail::PassState *> made(pieces);
  state_->render(desc, made);
  std::vector<RenderPass> out;
  for (auto *pass : made) {
    out.push_back(RenderPass(pass));
  }
  return out;
}

void detail::FrameState::render(const RenderPassDesc &desc, std::span<PassState *> out)
{
  auto &frame = *this;
  auto pieces = out.size();
  require(pieces > 0, "A render pass needs at least one piece");
  require(desc.colors.size() <= D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT, "A render pass has at most 8 colour targets");

  u32 width = desc.width;
  u32 height = desc.height;
  auto measure = [&](const TextureObject &texture, u32 mip) {
    auto level_width = std::max(1u, texture.desc.width >> mip);
    auto level_height = std::max(1u, texture.desc.height >> mip);
    width = width ? std::min(width, level_width) : level_width;
    height = height ? std::min(height, level_height) : level_height;
  };

  frame.need(desc.uses, graphics_queue);
  D3D12_CPU_DESCRIPTOR_HANDLE colors[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
  require(slot.color_count + desc.colors.size() <= target_limit, "A frame has too many colour targets");
  for (std::size_t i = 0; i < desc.colors.size(); ++i) {
    auto &target = desc.colors[i];
    auto &texture = device.texture(target.texture);
    require(
      texture.desc.target && !format_info(texture.desc.format).depth,
      "A colour target was not created with target");
    frame.need(texture, {target.mip, 1, target.layer, 1}, D3D12_RESOURCE_STATE_RENDER_TARGET);
    measure(texture, target.mip);
    colors[i] = slot.color_targets->GetCPUDescriptorHandleForHeapStart();
    colors[i].ptr += static_cast<std::size_t>(slot.color_count++) * device.color_size;
    D3D12_RENDER_TARGET_VIEW_DESC view{.Format = native_format(texture.desc.format).view};
    if (texture.desc.kind == TextureKind::volume) {
      view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
      view.Texture3D = {target.mip, target.layer, 1};
    } else if (texture.desc.samples > 1) {
      view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
      view.Texture2DMSArray = {target.layer, 1};
    } else {
      view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
      view.Texture2DArray = {target.mip, target.layer, 1, 0};
    }
    device.device->CreateRenderTargetView(texture.resource.Get(), &view, colors[i]);
    if (target.resolve) {
      auto &resolved = device.texture(target.resolve);
      require(texture.desc.samples > 1 && resolved.desc.samples == 1, "Only a multisampled target can be resolved");
      frame.need(resolved, {0, 1, 0, 1}, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    }
  }
  D3D12_CPU_DESCRIPTOR_HANDLE depth{};
  if (desc.depth.texture) {
    auto &target = desc.depth;
    auto &texture = device.texture(target.texture);
    auto &format = native_format(texture.desc.format);
    require(format.info.depth, "A depth target needs a depth format");
    require(!target.read_only || target.load == Load::load, "A read-only depth target cannot be cleared");
    auto state = target.read_only ? D3D12_RESOURCE_STATE_DEPTH_READ : D3D12_RESOURCE_STATE_DEPTH_WRITE;
    frame.need(texture, {target.mip, 1, target.layer, 1}, state);
    measure(texture, target.mip);
    require(slot.depth_count < target_limit, "A frame has too many depth targets");
    depth = slot.depth_targets->GetCPUDescriptorHandleForHeapStart();
    depth.ptr += static_cast<std::size_t>(slot.depth_count++) * device.depth_size;
    D3D12_DEPTH_STENCIL_VIEW_DESC view{.Format = format.depth};
    if (target.read_only) {
      view.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
      if (format.info.stencil) {
        view.Flags |= D3D12_DSV_FLAG_READ_ONLY_STENCIL;
      }
    }
    if (texture.desc.samples > 1) {
      view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY;
      view.Texture2DMSArray = {target.layer, 1};
    } else {
      view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
      view.Texture2DArray = {target.mip, target.layer, 1};
    }
    device.device->CreateDepthStencilView(texture.resource.Get(), &view, depth);
  }

  for (std::size_t piece = 0; piece < pieces; ++piece) {
    auto &pass = piece ? frame.place(std::format("{} {}", desc.name, piece), graphics_queue)
                       : frame.place(desc.name, graphics_queue);
    out[piece] = &pass;
    auto *list = pass.list;
    if (!list) {
      continue;
    }
    if (piece == 0) {
      for (std::size_t i = 0; i < desc.colors.size(); ++i) {
        auto &target = desc.colors[i];
        if (target.load == Load::clear) {
          list->ClearRenderTargetView(colors[i], target.clear.data(), 0, nullptr);
        } else if (target.load == Load::discard) {
          auto &texture = device.texture(target.texture);
          D3D12_DISCARD_REGION region{0, nullptr, target.mip + target.layer * texture.desc.mips, 1};
          list->DiscardResource(texture.resource.Get(), &region);
        }
      }
      if (desc.depth.texture && desc.depth.load != Load::load) {
        auto &target = desc.depth;
        auto &texture = device.texture(target.texture);
        if (target.load == Load::clear) {
          auto flags = D3D12_CLEAR_FLAG_DEPTH;
          if (format_info(texture.desc.format).stencil) {
            flags |= D3D12_CLEAR_FLAG_STENCIL;
          }
          list->ClearDepthStencilView(depth, flags, target.clear, target.clear_stencil, 0, nullptr);
        } else {
          D3D12_DISCARD_REGION region{0, nullptr, target.mip + target.layer * texture.desc.mips, 1};
          list->DiscardResource(texture.resource.Get(), &region);
        }
      }
    }
    list
      ->OMSetRenderTargets(static_cast<UINT>(desc.colors.size()), colors, FALSE, desc.depth.texture ? &depth : nullptr);
    D3D12_VIEWPORT viewport{0, 0, static_cast<f32>(width), static_cast<f32>(height), 0, 1};
    list->RSSetViewports(1, &viewport);
    D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    list->RSSetScissorRects(1, &scissor);
  }

  // The last piece averages the samples once everything has been drawn.
  auto &last = *out.back();
  for (auto &target : desc.colors) {
    if (!target.resolve) {
      continue;
    }
    auto &source = device.texture(target.texture);
    auto index = target.mip + target.layer * source.desc.mips;
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition =
      {source.resource.Get(), index, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE};
    last.after.push_back(barrier);
    last.resolves.push_back({
      source.resource.Get(),
      index,
      device.texture(target.resolve).resource.Get(),
      native_format(source.desc.format).view,
    });
    source.states[index] = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
  }
}

ComputePass Frame::compute(const PassDesc &desc)
{
  auto queue = desc.async ? detail::compute_queue : detail::graphics_queue;
  state_->need(desc.uses, queue);
  return ComputePass(&state_->place(desc.name, queue));
}

CopyPass Frame::copy(const PassDesc &desc)
{
  detail::require(!desc.async, "Only compute passes can be async");
  state_->need(desc.uses, detail::graphics_queue);
  return CopyPass(&state_->place(desc.name, detail::graphics_queue));
}

FrameMemory Frame::allocate(std::size_t size, std::size_t alignment)
{
  detail::require(size && alignment, "Frame memory needs a size and an alignment");
  return state_->allocate(size, alignment);
}

u32 Frame::structured_bytes(std::span<const std::byte> bytes, u32 stride)
{
  auto &device = state_->device;
  if (bytes.empty()) {
    return no_index;
  }
  // Views count in elements from the start of the chunk.
  auto memory = state_->allocate(bytes.size(), stride);
  std::memcpy(memory.bytes.data(), bytes.data(), bytes.size());
  auto [resource, offset] = state_->locate(memory);
  auto index = device.make_buffer_view(resource, offset, bytes.size(), stride, false);
  std::scoped_lock lock(state_->slot.memory_mutex);
  state_->slot.descriptors.push_back(index);
  return index;
}

u32 Frame::raw(std::span<const std::byte> bytes)
{
  auto &device = state_->device;
  if (bytes.empty()) {
    return no_index;
  }
  auto size = (bytes.size() + 3) / 4 * 4;
  auto memory = state_->allocate(size, 16);
  std::memcpy(memory.bytes.data(), bytes.data(), bytes.size());
  auto [resource, offset] = state_->locate(memory);
  auto index = device.make_buffer_view(resource, offset, size, 0, false);
  std::scoped_lock lock(state_->slot.memory_mutex);
  state_->slot.descriptors.push_back(index);
  return index;
}

Readback Frame::read_back(Texture texture, u32 mip, u32 layer)
{
  auto &device = state_->device;
  auto &object = device.texture(texture);
  detail::TextureCopy copy;
  bool planned = copy.plan(object.desc, {.mip = mip, .layer = layer}, ~0ull, 0) && object.desc.samples == 1;
  detail::require(planned, "This level or layer does not exist, or the texture is multisampled");
  auto read = device.start_read(copy.size);
  if (!read.allocation) {
    return {};
  }
  state_->need(object, {mip, 1, layer, 1}, D3D12_RESOURCE_STATE_COPY_SOURCE);
  auto &pass = state_->place("Read back", detail::graphics_queue);
  if (pass.list) {
    D3D12_TEXTURE_COPY_LOCATION to{read.allocation->GetResource(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    to.PlacedFootprint = copy.footprint(0);
    D3D12_TEXTURE_COPY_LOCATION from{object.resource.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    from.SubresourceIndex = mip + layer * object.desc.mips;
    pass.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  }
  pass.finish();
  read.row_size = copy.row_size;
  read.row_pitch = copy.pitch;
  read.rows = static_cast<u64>(copy.rows) * copy.region.depth;
  Readback readback{read.id};
  state_->slot.reads.push_back(std::move(read));
  return readback;
}

Readback Frame::read_back(Buffer buffer, u64 offset, u64 size)
{
  auto &device = state_->device;
  auto &object = device.buffer(buffer);
  detail::require(offset < object.desc.size, "This part of the buffer does not exist");
  size = std::min(size, object.desc.size - offset);
  auto read = device.start_read(size);
  if (!read.allocation) {
    return {};
  }
  state_->need(object, D3D12_RESOURCE_STATE_COPY_SOURCE);
  auto &pass = state_->place("Read back", detail::graphics_queue);
  if (pass.list) {
    pass.list->CopyBufferRegion(read.allocation->GetResource(), 0, object.resource.Get(), offset, size);
  }
  pass.finish();
  read.row_size = size;
  read.row_pitch = size;
  read.rows = 1;
  Readback readback{read.id};
  state_->slot.reads.push_back(std::move(read));
  return readback;
}

} // namespace dazzle
