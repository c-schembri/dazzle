#include "copy.hpp"
#include "state.hpp"
#include <algorithm>

namespace dazzle {

namespace {

constexpr std::size_t local_memory = 64 << 10;

ID3D12GraphicsCommandList6 *list_of(detail::PassState *state)
{
  detail::require(state && !state->ended, "This pass has already ended");
  return state->list;
}

DXGI_FORMAT index_format(u32 size)
{
  detail::require(size == 2 || size == 4, "Indices have two or four bytes");
  return size == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
}

// Set the pipeline of a pass. Returns null if it cannot be used.
std::shared_ptr<detail::PipelineBuild> use_pipeline(detail::PassState &state, Pipeline pipeline, bool graphics)
{
  auto build = state.frame->device.pipeline(pipeline);
  detail::require(build->is_graphics == graphics, "This kind of pass cannot use this kind of pipeline");
  state.ready = state.list && detail::wait_for_build(*build) == PipelineStatus::ready;
  if (!state.ready) {
    return nullptr;
  }
  state.list->SetPipelineState(build->state.Get());
  return build;
}

} // namespace

Pass::Pass(Pass &&other) noexcept : state_(std::exchange(other.state_, nullptr))
{
}

Pass &Pass::operator=(Pass &&other) noexcept
{
  end();
  state_ = std::exchange(other.state_, nullptr);
  return *this;
}

Pass::~Pass()
{
  end();
}

void Pass::end()
{
  if (auto *state = std::exchange(state_, nullptr)) {
    state->finish();
  }
}

void Pass::set_constants(const void *data, u32 size)
{
  auto *list = list_of(state_);
  if (!list) {
    return;
  }
  // Both kinds of work have their own set, and a compute pass only needs one.
  if (state_->queue == detail::graphics_queue) {
    list->SetGraphicsRoot32BitConstants(detail::root_constants, size / 4, data, 0);
  }
  list->SetComputeRoot32BitConstants(detail::root_constants, size / 4, data, 0);
}

void Pass::uniforms(u32 slot, u64 address)
{
  detail::require(slot == 1 || slot == 2, "Uniforms go to register b1 or b2");
  auto *list = list_of(state_);
  if (!list) {
    return;
  }
  auto parameter = detail::root_uniforms + slot - 1;
  if (state_->queue == detail::graphics_queue) {
    list->SetGraphicsRootConstantBufferView(parameter, address);
  }
  list->SetComputeRootConstantBufferView(parameter, address);
}

u64 Pass::copy_to_frame(const void *data, std::size_t size)
{
  constexpr std::size_t alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
  (void)list_of(state_);
  auto &local = state_->local;
  if (size > local.bytes.size()) {
    local = state_->frame->allocate(std::max(local_memory, size), alignment);
  }
  std::memcpy(local.bytes.data(), data, size);
  auto address = local.address;
  auto step = std::min((size + alignment - 1) / alignment * alignment, local.bytes.size());
  local = {local.bytes.subspan(step), local.address + step};
  return address;
}

void Pass::begin_label(std::string_view name)
{
  if (auto *list = list_of(state_)) {
    // 1 marks plain text, which PIX and RenderDoc both read.
    std::string text(name);
    list->BeginEvent(1, text.c_str(), static_cast<UINT>(text.size() + 1));
  }
}

void Pass::end_label()
{
  if (auto *list = list_of(state_)) {
    list->EndEvent();
  }
}

void *Pass::native_list() const noexcept
{
  return state_ ? state_->list : nullptr;
}

bool RenderPass::bind(Pipeline pipeline)
{
  (void)list_of(state_);
  auto build = use_pipeline(*state_, pipeline, true);
  if (!build) {
    return false;
  }
  state_->list->IASetPrimitiveTopology(build->topology);
  return true;
}

void RenderPass::viewport(const Viewport &viewport)
{
  if (auto *list = list_of(state_)) {
    D3D12_VIEWPORT
    native{viewport.x, viewport.y, viewport.width, viewport.height, viewport.near_depth, viewport.far_depth};
    list->RSSetViewports(1, &native);
  }
}

void RenderPass::scissor(i32 x, i32 y, u32 width, u32 height)
{
  if (auto *list = list_of(state_)) {
    D3D12_RECT native{x, y, x + static_cast<LONG>(width), y + static_cast<LONG>(height)};
    list->RSSetScissorRects(1, &native);
  }
}

void RenderPass::stencil_reference(u8 value)
{
  if (auto *list = list_of(state_)) {
    list->OMSetStencilRef(value);
  }
}

void RenderPass::vertices(u32 slot, Buffer buffer, u32 stride, u64 offset)
{
  if (auto *list = list_of(state_)) {
    auto &object = state_->frame->device.buffer(buffer);
    detail::require(offset <= object.desc.size, "Vertices start behind the end of their buffer");
    D3D12_VERTEX_BUFFER_VIEW view{object.address + offset, static_cast<UINT>(object.desc.size - offset), stride};
    list->IASetVertexBuffers(slot, 1, &view);
  }
}

void RenderPass::vertices(u32 slot, FrameMemory memory, u32 stride)
{
  if (auto *list = list_of(state_)) {
    D3D12_VERTEX_BUFFER_VIEW view{memory.address, static_cast<UINT>(memory.bytes.size()), stride};
    list->IASetVertexBuffers(slot, 1, &view);
  }
}

void RenderPass::indices(Buffer buffer, u32 index_size, u64 offset)
{
  if (auto *list = list_of(state_)) {
    auto &object = state_->frame->device.buffer(buffer);
    detail::require(offset <= object.desc.size, "Indices start behind the end of their buffer");
    D3D12_INDEX_BUFFER_VIEW view{
      object.address + offset,
      static_cast<UINT>(object.desc.size - offset),
      index_format(index_size)};
    list->IASetIndexBuffer(&view);
  }
}

void RenderPass::indices(FrameMemory memory, u32 index_size)
{
  if (auto *list = list_of(state_)) {
    D3D12_INDEX_BUFFER_VIEW view{memory.address, static_cast<UINT>(memory.bytes.size()), index_format(index_size)};
    list->IASetIndexBuffer(&view);
  }
}

void RenderPass::draw(u32 vertices, u32 instances, u32 first_vertex, u32 first_instance)
{
  auto *list = list_of(state_);
  if (state_->ready) {
    list->DrawInstanced(vertices, instances, first_vertex, first_instance);
  }
}

void RenderPass::draw_indexed(u32 indices, u32 instances, u32 first_index, i32 vertex_offset, u32 first_instance)
{
  auto *list = list_of(state_);
  if (state_->ready) {
    list->DrawIndexedInstanced(indices, instances, first_index, vertex_offset, first_instance);
  }
}

void RenderPass::draw_mesh(u32 x, u32 y, u32 z)
{
  auto *list = list_of(state_);
  if (state_->ready) {
    list->DispatchMesh(x, y, z);
  }
}

namespace {

void execute_indirect(
  detail::PassState &state,
  ID3D12CommandSignature *signature,
  Buffer arguments,
  u64 offset,
  u32 limit,
  Buffer count,
  u64 count_offset)
{
  if (!state.ready || !limit) {
    return;
  }
  auto &device = state.frame->device;
  auto *counts = count ? device.buffer(count).resource.Get() : nullptr;
  state.list->ExecuteIndirect(signature, limit, device.buffer(arguments).resource.Get(), offset, counts, count_offset);
}

} // namespace

void RenderPass::draw_indirect(Buffer arguments, u64 offset, u32 limit, Buffer count, u64 count_offset)
{
  (void)list_of(state_);
  auto *signature = state_->frame->device.draw_arguments.Get();
  execute_indirect(*state_, signature, arguments, offset, limit, count, count_offset);
}

void RenderPass::draw_constant(u32 value)
{
  if (auto *list = list_of(state_)) {
    list->SetGraphicsRoot32BitConstant(detail::root_draw, value, 0);
  }
}

void RenderPass::draw_indexed_indirect(Buffer arguments, u64 offset, u32 limit, Buffer count, u64 count_offset)
{
  (void)list_of(state_);
  auto *signature = state_->frame->device.draw_indexed_arguments.Get();
  execute_indirect(*state_, signature, arguments, offset, limit, count, count_offset);
}

void RenderPass::draw_indexed_batched(Buffer arguments, u64 offset, u32 limit, Buffer count, u64 count_offset)
{
  (void)list_of(state_);
  auto *signature = state_->frame->device.batched_arguments.Get();
  execute_indirect(*state_, signature, arguments, offset, limit, count, count_offset);
}

void RenderPass::draw_mesh_indirect(Buffer arguments, u64 offset, u32 limit, Buffer count, u64 count_offset)
{
  (void)list_of(state_);
  auto *signature = state_->frame->device.mesh_arguments.Get();
  execute_indirect(*state_, signature, arguments, offset, limit, count, count_offset);
}

void RenderPass::shading_rate(ShadingRate rate)
{
  auto *list = list_of(state_);
  auto &capabilities = state_->frame->device.capabilities;
  if (!list || !capabilities.shading_rate) {
    return;
  }
  D3D12_SHADING_RATE_COMBINER combiners[] = {D3D12_SHADING_RATE_COMBINER_PASSTHROUGH, D3D12_SHADING_RATE_COMBINER_MAX};
  list->RSSetShadingRate(static_cast<D3D12_SHADING_RATE>(rate), capabilities.shading_rate_image ? combiners : nullptr);
}

void RenderPass::shading_rate_image(Texture image)
{
  auto *list = list_of(state_);
  auto &device = state_->frame->device;
  if (!list || !device.capabilities.shading_rate_image) {
    return;
  }
  list->RSSetShadingRateImage(image ? device.texture(image).resource.Get() : nullptr);
}

bool ComputePass::bind(Pipeline pipeline)
{
  (void)list_of(state_);
  state_->rays = nullptr;
  return use_pipeline(*state_, pipeline, false) != nullptr;
}

void ComputePass::dispatch(u32 x, u32 y, u32 z)
{
  auto *list = list_of(state_);
  if (state_->ready) {
    list->Dispatch(x, y, z);
  }
}

void ComputePass::dispatch_indirect(Buffer arguments, u64 offset)
{
  (void)list_of(state_);
  auto *signature = state_->frame->device.dispatch_arguments.Get();
  execute_indirect(*state_, signature, arguments, offset, 1, {}, 0);
}

void ComputePass::storage_barrier(Buffer buffer)
{
  if (auto *list = list_of(state_)) {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
    barrier.UAV.pResource = state_->frame->device.buffer(buffer).resource.Get();
    list->ResourceBarrier(1, &barrier);
  }
}

void ComputePass::storage_barrier(Texture texture)
{
  if (auto *list = list_of(state_)) {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
    barrier.UAV.pResource = state_->frame->device.texture(texture).resource.Get();
    list->ResourceBarrier(1, &barrier);
  }
}

void CopyPass::copy(Buffer source, Buffer destination, u64 size, u64 source_offset, u64 destination_offset)
{
  if (auto *list = list_of(state_)) {
    auto &device = state_->frame->device;
    auto *to = device.buffer(destination).resource.Get();
    list->CopyBufferRegion(to, destination_offset, device.buffer(source).resource.Get(), source_offset, size);
  }
}

void CopyPass::copy(Texture source, const TextureRegion &from, Texture destination, const TextureRegion &to)
{
  auto *list = list_of(state_);
  if (!list) {
    return;
  }
  auto &device = state_->frame->device;
  auto &source_object = device.texture(source);
  auto &destination_object = device.texture(destination);
  auto region = detail::complete(source_object.desc, from);
  D3D12_TEXTURE_COPY_LOCATION input{source_object.resource.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
  input.SubresourceIndex = from.mip + from.layer * source_object.desc.mips;
  D3D12_TEXTURE_COPY_LOCATION output{destination_object.resource.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
  output.SubresourceIndex = to.mip + to.layer * destination_object.desc.mips;
  D3D12_BOX
  box{region.x, region.y, region.z, region.x + region.width, region.y + region.height, region.z + region.depth};
  // Depth and multisampled textures only copy whole levels, which is what no box means.
  bool whole = !(from.x | from.y | from.z | from.width | from.height | from.depth);
  list->CopyTextureRegion(&output, to.x, to.y, to.z, &input, whole ? nullptr : &box);
}

void CopyPass::write(Buffer destination, std::span<const std::byte> data, u64 offset)
{
  auto *list = list_of(state_);
  if (!list || data.empty()) {
    return;
  }
  auto memory = state_->frame->allocate(data.size(), 16);
  std::memcpy(memory.bytes.data(), data.data(), data.size());
  auto [source, from] = state_->frame->locate(memory);
  auto &object = state_->frame->device.buffer(destination);
  list->CopyBufferRegion(object.resource.Get(), offset, source, from, data.size());
}

void CopyPass::write(Texture destination, const TextureRegion &region, std::span<const std::byte> data, u32 row_pitch)
{
  auto *list = list_of(state_);
  auto &object = state_->frame->device.texture(destination);
  detail::TextureCopy copy;
  detail::require(
    copy.plan(object.desc, region, data.size(), row_pitch),
    "This region does not fit the texture or the data");
  if (!list) {
    return;
  }
  auto memory = state_->frame->allocate(copy.size, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
  copy.write(memory.bytes.data(), data);
  auto [source, from] = state_->frame->locate(memory);
  copy.record(list, object.resource.Get(), region.mip + region.layer * object.desc.mips, source, from);
}

} // namespace dazzle
