#include "state.hpp"
#include <MipFlatCS.h>
#include <MipVolumeCS.h>
#include <algorithm>

namespace dazzle {

namespace detail {

Result<void> create_mip_pipelines(Device &device)
{
  auto &state = device.state();
  auto flat = device.create_pipeline(ComputePipelineDesc{Shader(MipFlatCS), "Mip levels"});
  if (!flat) {
    return fail(flat.error());
  }
  auto volume = device.create_pipeline(ComputePipelineDesc{Shader(MipVolumeCS), "Mip levels of volumes"});
  if (!volume) {
    return fail(volume.error());
  }
  state.mip_pipelines[0] = *flat;
  state.mip_pipelines[1] = *volume;
  return {};
}

} // namespace detail

void Frame::generate_mips(Texture texture, bool keep_coverage)
{
  using namespace detail;
  auto &device = state_->device;
  auto &object = device.texture(texture);
  auto &desc = object.desc;
  require(desc.storage, "generate_mips() needs a texture with storage");
  if (desc.mips < 2) {
    return;
  }
  bool volume = desc.kind == TextureKind::volume;
  auto keep = [&](u32 index) {
    std::scoped_lock lock(state_->slot.memory_mutex);
    state_->slot.descriptors.push_back(index);
    return index;
  };

  // Each level is written by one dispatch and read by the next. Passes count levels as a whole, so the steps in
  // between are made here.
  state_->need(object, {0, 1}, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
  state_->need(object, {1, all}, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  auto &state = state_->place("Mip levels", graphics_queue);
  ComputePass pass(&state);
  pass.bind(device.mip_pipelines[volume ? 1 : 0]);

  // Cubes are sampled as plain layers here.
  auto layers = desc;
  if (desc.kind == TextureKind::cube) {
    layers.kind = TextureKind::flat;
  }
  for (u32 mip = 1; mip < desc.mips; ++mip) {
    auto size = [&](u32 full) {
      return std::max(1u, full >> mip);
    };

    struct Constants {
      u32 source;
      u32 target;
      u32 width;
      u32 height;
      u32 depth;
      u32 srgb;
      f32 alpha_scale;
    } constants{
      .source = keep(device.make_sampled(object.resource.Get(), layers, {mip - 1, 1, 0, all}, false, true)),
      .target = keep(device.make_storage(object.resource.Get(), desc, mip, true)),
      .width = size(desc.width),
      .height = size(desc.height),
      .depth = size(desc.depth),
      .srgb = format_info(desc.format).srgb,
      .alpha_scale = keep_coverage ? 1.1f : 1.0f,
    };

    pass.constants(constants);
    if (volume) {
      pass.dispatch((constants.width + 3) / 4, (constants.height + 3) / 4, (constants.depth + 3) / 4);
    } else {
      pass.dispatch((constants.width + 7) / 8, (constants.height + 7) / 8, desc.layers);
    }
    for (u32 layer = 0; layer < desc.layers; ++layer) {
      auto index = mip + layer * desc.mips;
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
      barrier.Transition = {
        object.resource.Get(),
        index,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
      };
      if (state.list) {
        state.list->ResourceBarrier(1, &barrier);
      }
      object.states[index] = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    }
  }
}

} // namespace dazzle
