#include "state.hpp"
#include <algorithm>

namespace dazzle {

namespace detail {

namespace {

using BuildInputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS;

std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> native_geometries(const DeviceState &device, const RayMeshDesc &desc)
{
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> out;
  for (auto &geometry : desc.geometries) {
    D3D12_RAYTRACING_GEOMETRY_DESC native{.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES};
    native.Flags = geometry.opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    if (geometry.boxes) {
      native.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
      native.AABBs = {
        geometry.box_count,
        {device.buffer(geometry.boxes).address + geometry.box_offset, geometry.box_stride}};
      out.push_back(native);
      continue;
    }
    auto &triangles = native.Triangles;
    triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    triangles.VertexCount = geometry.vertex_count;
    triangles.VertexBuffer = {
      device.buffer(geometry.vertices).address + geometry.vertex_offset,
      geometry.vertex_stride};
    if (geometry.indices) {
      triangles.IndexFormat = geometry.index_size == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
      triangles.IndexCount = geometry.index_count;
      triangles.IndexBuffer = device.buffer(geometry.indices).address + geometry.index_offset;
    }
    out.push_back(native);
  }
  return out;
}

BuildInputs mesh_inputs(const RayMeshDesc &desc, std::span<const D3D12_RAYTRACING_GEOMETRY_DESC> geometries)
{
  BuildInputs inputs{.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL};
  inputs.Flags = desc.fast_build ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD
                                 : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
  if (desc.updatable) {
    inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
  }
  if (desc.compactable) {
    inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
  }
  inputs.NumDescs = static_cast<UINT>(geometries.size());
  inputs.pGeometryDescs = geometries.data();
  return inputs;
}

BuildInputs scene_inputs(u32 count, u64 instances)
{
  BuildInputs inputs{.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL};
  inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
  inputs.NumDescs = count;
  inputs.InstanceDescs = instances;
  return inputs;
}

u64 align_up(u64 value, u64 alignment)
{
  return (value + alignment - 1) / alignment * alignment;
}

} // namespace

Result<Buffer> DeviceState::create_ray_buffer(u64 size, bool acceleration, std::string name)
{
  D3D12_RESOURCE_DESC desc{
    .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
    .Width = size,
    .Height = 1,
    .DepthOrArraySize = 1,
    .MipLevels = 1,
    .SampleDesc = {1, 0},
    .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  D3D12MA::ALLOCATION_DESC memory{.HeapType = D3D12_HEAP_TYPE_DEFAULT};
  auto state = acceleration ? D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE : D3D12_RESOURCE_STATE_COMMON;
  BufferObject object;
  object.desc = {.size = size, .name = std::move(name)};
  object.acceleration = acceleration;
  auto made = allocator
                ->CreateResource(&memory, &desc, state, nullptr, &object.allocation, IID_PPV_ARGS(&object.resource));
  if (auto result = checked(made); !result) {
    return fail(result.error());
  }
  object.resource->SetName(wide(object.desc.name).c_str());
  object.address = object.resource->GetGPUVirtualAddress();
  auto handle = buffers.add(std::move(object));
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  return handle;
}

} // namespace detail

Result<RayMesh> Device::create_ray_mesh(const RayMeshDesc &desc)
{
  if (!state_->capabilities.ray_tracing) {
    return fail(Errc::unsupported_feature);
  }
  bool valid = !desc.geometries.empty() && std::ranges::all_of(desc.geometries, [](const RayGeometry &geometry) {
    if (geometry.boxes) {
      return geometry.box_count && geometry.box_stride >= sizeof(RayBox) && geometry.box_stride % 8 == 0;
    }
    return geometry.vertices && geometry.vertex_count && (geometry.index_size == 2 || geometry.index_size == 4);
  });
  auto boxes = std::ranges::count_if(desc.geometries, [](const RayGeometry &geometry) {
    return static_cast<bool>(geometry.boxes);
  });
  valid = valid && (boxes == 0 || static_cast<std::size_t>(boxes) == desc.geometries.size());
  if (!valid) {
    return fail(Errc::invalid_argument);
  }
  auto geometries = detail::native_geometries(*state_, desc);
  auto inputs = detail::mesh_inputs(desc, geometries);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
  state_->device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
  if (!sizes.ResultDataMaxSizeInBytes) {
    return fail(Errc::invalid_argument);
  }
  auto storage = state_->create_ray_buffer(sizes.ResultDataMaxSizeInBytes, true, desc.name);
  if (!storage) {
    return fail(storage.error());
  }
  return state_->ray_meshes.add({
    .desc = desc,
    .storage = *storage,
    .build_scratch = sizes.ScratchDataSizeInBytes,
    .update_scratch = sizes.UpdateScratchDataSizeInBytes,
    .full_size = sizes.ResultDataMaxSizeInBytes,
  });
}

Result<RayScene> Device::create_ray_scene(u32 instance_limit, std::string name)
{
  if (!state_->capabilities.ray_tracing) {
    return fail(Errc::unsupported_feature);
  }
  if (!instance_limit) {
    return fail(Errc::invalid_argument);
  }
  auto inputs = detail::scene_inputs(instance_limit, 0);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
  state_->device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
  auto storage = state_->create_ray_buffer(sizes.ResultDataMaxSizeInBytes, true, std::move(name));
  if (!storage) {
    return fail(storage.error());
  }
  auto &object = state_->buffer(*storage);
  D3D12_SHADER_RESOURCE_VIEW_DESC view{};
  view.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.RaytracingAccelerationStructure.Location = object.address;
  object.sampled = state_->allocate_view();
  state_->device->CreateShaderResourceView(nullptr, &view, state_->view_handle(object.sampled));
  return state_->ray_scenes.add({*storage, instance_limit, sizes.ScratchDataSizeInBytes});
}

u64 Device::memory(RayMesh mesh) const
{
  auto *object = state_->ray_meshes.find(mesh);
  detail::require(object, "This ray mesh was destroyed or never existed");
  return state_->buffer(object->storage).desc.size;
}

void Device::destroy(RayMesh mesh)
{
  detail::RayMeshObject object;
  if (state_->ray_meshes.remove(mesh, object)) {
    destroy(object.storage);
  }
}

void Device::destroy(RayScene scene)
{
  detail::RaySceneObject object;
  if (state_->ray_scenes.remove(scene, object)) {
    destroy(object.storage);
  }
}

Buffer Device::buffer(RayScene scene) const
{
  auto *object = state_->ray_scenes.find(scene);
  detail::require(object, "This ray scene was destroyed or never existed");
  return object->storage;
}

u32 Device::sampled(RayScene scene) const
{
  return sampled(buffer(scene));
}

void Frame::build(std::span<const RayMesh> meshes, bool async)
{
  build_meshes(meshes, false, async);
}

void Frame::update(std::span<const RayMesh> meshes, bool async)
{
  build_meshes(meshes, true, async);
}

void Frame::build_meshes(std::span<const RayMesh> meshes, bool update, bool async)
{
  using namespace detail;
  auto &frame = *state_;
  auto &device = frame.device;
  constexpr u64 alignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
  u64 scratch_size = 0;
  u32 compactable = 0;
  for (auto mesh : meshes) {
    auto *object = device.ray_meshes.find(mesh);
    require(object, "This ray mesh was destroyed or never existed");
    require(!update || (object->desc.updatable && object->built), "Only updatable meshes that were built can follow");
    if (!update && device.buffer(object->storage).desc.size < object->full_size) {
      // It was compacted, and a new build needs all of its room again.
      auto storage = device.create_ray_buffer(object->full_size, true, object->desc.name);
      if (!storage) {
        frame.forget_uses();
        return;
      }
      device.discard(object->storage);
      object->storage = *storage;
    }
    compactable += !update && object->desc.compactable;
    frame.need(device.buffer(object->storage), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (auto &geometry : object->desc.geometries) {
      for (auto buffer : {geometry.vertices, geometry.indices, geometry.boxes}) {
        if (buffer) {
          frame.need(device.buffer(buffer), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
      }
    }
    scratch_size += align_up(update ? object->update_scratch : object->build_scratch, alignment);
  }
  auto scratch = meshes.empty() ? Result<Buffer>(Buffer{}) : device.create_ray_buffer(scratch_size, false, "Scratch");
  if (!scratch || meshes.empty()) {
    frame.forget_uses();
    return;
  }
  // Without it the meshes only stay larger than they need to be.
  auto sizes = compactable ? device.create_ray_buffer(compactable * sizeof(u64), false, "Ray mesh sizes")
                           : Result<Buffer>(Buffer{});
  auto shared = std::make_shared<CompactSizes>();
  compactable = 0;
  if (sizes && *sizes) {
    frame.need(device.buffer(*sizes), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  frame.need(device.buffer(*scratch), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  auto &pass = frame.place(update ? "Update ray meshes" : "Build ray meshes", async ? compute_queue : graphics_queue);
  u64 address = device.buffer(*scratch).address;
  for (auto mesh : meshes) {
    auto &object = *device.ray_meshes.find(mesh);
    auto geometries = native_geometries(device, object.desc);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{
      .DestAccelerationStructureData = device.buffer(object.storage).address,
      .Inputs = mesh_inputs(object.desc, geometries),
      .ScratchAccelerationStructureData = address,
    };
    if (update) {
      build.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
      build.SourceAccelerationStructureData = build.DestAccelerationStructureData;
    }
    address += align_up(update ? object.update_scratch : object.build_scratch, alignment);
    object.built = true;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC told{
      .InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE};
    bool tell = !update && object.desc.compactable && sizes;
    if (tell) {
      told.DestBuffer = device.buffer(*sizes).address + compactable * sizeof(u64);
      object.sizes = shared;
      object.size_index = compactable++;
    }
    if (pass.list) {
      pass.list->BuildRaytracingAccelerationStructure(&build, tell, tell ? &told : nullptr);
    }
  }
  pass.finish();
  device.discard(*scratch);
  if (compactable) {
    shared->readback = read_back(*sizes);
    device.discard(*sizes);
  }
}

u32 Frame::compact(std::span<const RayMesh> meshes, bool async)
{
  using namespace detail;
  auto &frame = *state_;
  auto &device = frame.device;

  struct Move {
    Buffer from;
    Buffer to;
  };

  std::vector<Move> moves;
  for (auto mesh : meshes) {
    auto *object = device.ray_meshes.find(mesh);
    require(object, "This ray mesh was destroyed or never existed");
    if (!object->sizes) {
      continue;
    }
    auto &sizes = *object->sizes;
    if (sizes.values.empty()) {
      std::vector<std::byte> bytes;
      if (!device.read(sizes.readback, bytes)) {
        continue;
      }
      sizes.values.resize(bytes.size() / sizeof(u64));
      std::memcpy(sizes.values.data(), bytes.data(), sizes.values.size() * sizeof(u64));
    }
    auto size = sizes.values[object->size_index];
    object->sizes.reset();
    if (!size || size >= device.buffer(object->storage).desc.size) {
      continue;
    }
    auto storage = device.create_ray_buffer(size, true, object->desc.name);
    if (!storage) {
      continue;
    }
    moves.push_back({object->storage, *storage});
    object->storage = *storage;
    frame.need(device.buffer(moves.back().from), D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    frame.need(device.buffer(moves.back().to), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  if (moves.empty()) {
    return 0;
  }
  auto &pass = frame.place("Compact ray meshes", async ? compute_queue : graphics_queue);
  for (auto &move : moves) {
    if (pass.list) {
      pass.list->CopyRaytracingAccelerationStructure(
        device.buffer(move.to).address,
        device.buffer(move.from).address,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
    }
  }
  pass.finish();
  for (auto &move : moves) {
    device.discard(move.from);
  }
  return static_cast<u32>(moves.size());
}

void Frame::build(RayScene scene, std::span<const RayInstance> instances, bool async)
{
  using namespace detail;
  auto &frame = *state_;
  auto &device = frame.device;
  auto *object = device.ray_scenes.find(scene);
  require(object, "This ray scene was destroyed or never existed");
  require(instances.size() <= object->limit, "There are more instances than the ray scene was created for");
  auto size = std::max<std::size_t>(1, instances.size()) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
  auto memory = frame.allocate(size, D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
  auto *out = reinterpret_cast<D3D12_RAYTRACING_INSTANCE_DESC *>(memory.bytes.data());
  for (auto &instance : instances) {
    auto *mesh = device.ray_meshes.find(instance.mesh);
    require(mesh && mesh->built, "A ray scene places a mesh that was never built");
    auto &storage = device.buffer(mesh->storage);
    frame.need(storage, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    D3D12_RAYTRACING_INSTANCE_DESC native{};
    std::memcpy(native.Transform, instance.transform.data(), sizeof(native.Transform));
    native.InstanceID = instance.id & 0xffffff;
    native.InstanceMask = instance.mask;
    native.InstanceContributionToHitGroupIndex = instance.hit_group & 0xffffff;
    native.Flags = instance.two_sided ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE
                                      : D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
    if (instance.ask_shaders) {
      native.Flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;
    }
    native.AccelerationStructure = storage.address;
    // The memory is slow to read, so it is only ever written, and once.
    std::memcpy(out++, &native, sizeof(native));
  }
  auto scratch = device.create_ray_buffer(object->scratch, false, "Scratch");
  if (!scratch) {
    frame.forget_uses();
    return;
  }
  auto &storage = device.buffer(object->storage);
  frame.need(storage, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  frame.need(device.buffer(*scratch), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  auto &pass = frame.place("Build ray scene", async ? compute_queue : graphics_queue);
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{
    .DestAccelerationStructureData = storage.address,
    .Inputs = scene_inputs(static_cast<u32>(instances.size()), memory.address),
    .ScratchAccelerationStructureData = device.buffer(*scratch).address,
  };
  if (pass.list) {
    pass.list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
  }
  pass.finish();
  device.discard(*scratch);
}

Result<RayPipeline> Device::create_ray_pipeline(const RayPipelineDesc &desc)
{
  using namespace detail;
  if (!state_->capabilities.ray_tracing) {
    return fail(Errc::unsupported_feature);
  }
  if (!desc.library || desc.generation.empty()) {
    return fail(Errc::invalid_argument);
  }
  // Names have to stay where they are while the description points at them.
  std::deque<std::wstring> names;
  auto name = [&](const std::string &text) -> LPCWSTR {
    return text.empty() ? nullptr : names.emplace_back(wide(text)).c_str();
  };
  D3D12_DXIL_LIBRARY_DESC library{};
  library.DXILLibrary = {desc.library.code().data(), desc.library.code().size()};
  std::vector<D3D12_HIT_GROUP_DESC> groups;
  for (std::size_t i = 0; i < desc.hit_groups.size(); ++i) {
    auto &group = desc.hit_groups[i];
    groups.push_back({
      names.emplace_back(std::format(L"Hit group {}", i)).c_str(),
      group.intersection.empty() ? D3D12_HIT_GROUP_TYPE_TRIANGLES : D3D12_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE,
      name(group.any),
      name(group.closest),
      name(group.intersection),
    });
  }
  // Name what is needed, because the file may hold shaders of other kinds too.
  std::vector<D3D12_EXPORT_DESC> exports;
  auto use_export = [&](const std::string &text) {
    auto known = [&](const D3D12_EXPORT_DESC &entry) {
      return wide(text) == entry.Name;
    };
    if (!text.empty() && std::ranges::none_of(exports, known)) {
      exports.push_back({name(text), nullptr, D3D12_EXPORT_FLAG_NONE});
    }
  };
  std::ranges::for_each(desc.generation, use_export);
  std::ranges::for_each(desc.misses, use_export);
  for (auto &group : desc.hit_groups) {
    use_export(group.closest);
    use_export(group.any);
    use_export(group.intersection);
  }
  library.NumExports = static_cast<UINT>(exports.size());
  library.pExports = exports.data();
  D3D12_RAYTRACING_SHADER_CONFIG shader{desc.payload_size, desc.attribute_size};
  D3D12_RAYTRACING_PIPELINE_CONFIG pipeline{desc.recursion};
  D3D12_GLOBAL_ROOT_SIGNATURE root{state_->root.Get()};
  std::vector<D3D12_STATE_SUBOBJECT> parts{
    {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library},
    {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &shader},
    {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipeline},
    {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &root},
  };
  for (auto &group : groups) {
    parts.push_back({D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group});
  }
  D3D12_STATE_OBJECT_DESC native{
    D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE,
    static_cast<UINT>(parts.size()),
    parts.data()};
  RayPipelineObject object;
  auto made = state_->device->CreateStateObject(&native, IID_PPV_ARGS(&object.state));
  if (FAILED(made)) {
    log_format(LogLevel::error, "Ray pipeline {} failed", desc.name);
    return fail(native_error(made) == Errc::device_lost ? Errc::device_lost : Errc::invalid_shader);
  }
  object.state->SetName(wide(desc.name).c_str());

  // One table after the other: generation, misses, hits.
  object.generations = static_cast<u32>(desc.generation.size());
  object.misses = static_cast<u32>(desc.misses.size());
  object.hits = static_cast<u32>(groups.size());
  auto records = object.generations + object.misses + object.hits;
  auto tables = state_->create_chunk(static_cast<u64>(records) * ray_record);
  if (!tables) {
    return fail(tables.error());
  }
  object.tables = tables->allocation;
  object.address = tables->address;
  ComPtr<ID3D12StateObjectProperties> properties;
  object.state.As(&properties);
  auto *record = tables->data;
  bool complete = true;
  auto add = [&](const std::wstring &shader_name) {
    auto *identifier = properties->GetShaderIdentifier(shader_name.c_str());
    complete &= identifier != nullptr;
    if (identifier) {
      std::memcpy(record, identifier, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
    }
    record += ray_record;
  };
  for (auto &entry : desc.generation) {
    add(wide(entry));
  }
  for (auto &entry : desc.misses) {
    add(wide(entry));
  }
  for (auto &group : groups) {
    add(group.HitGroupExport);
  }
  if (!complete) {
    return fail(Errc::invalid_shader);
  }
  return state_->ray_pipelines.add(std::move(object));
}

void Device::destroy(RayPipeline pipeline)
{
  detail::RayPipelineObject object;
  if (state_->ray_pipelines.remove(pipeline, object)) {
    state_->retire({.object = object.state});
    state_->retire({.allocation = object.tables});
  }
}

bool ComputePass::bind(RayPipeline pipeline)
{
  detail::require(state_ && !state_->ended, "This pass has already ended");
  state_->rays = state_->frame->device.ray_pipelines.find(pipeline);
  detail::require(state_->rays, "This ray pipeline was destroyed or never existed");
  if (state_->list) {
    state_->list->SetPipelineState1(state_->rays->state.Get());
  }
  state_->ready = false;
  return true;
}

void ComputePass::trace(u32 x, u32 y, u32 z, u32 generation)
{
  detail::require(state_ && !state_->ended && state_->rays, "trace() needs a bound ray pipeline");
  auto &rays = *state_->rays;
  detail::require(generation < rays.generations, "The ray pipeline has no such generation shader");
  constexpr u64 size = detail::ray_record;
  auto misses = rays.address + rays.generations * size;
  auto hits = misses + rays.misses * size;
  D3D12_DISPATCH_RAYS_DESC desc{
    .RayGenerationShaderRecord = {rays.address + generation * size, size},
    .MissShaderTable = {rays.misses ? misses : 0, rays.misses * size, size},
    .HitGroupTable = {rays.hits ? hits : 0, rays.hits * size, size},
    .Width = x,
    .Height = y,
    .Depth = z,
  };
  if (state_->list) {
    state_->list->DispatchRays(&desc);
  }
}

} // namespace dazzle
