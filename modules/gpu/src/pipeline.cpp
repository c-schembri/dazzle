#include "state.hpp"
#include <d3dx12/d3dx12_pipeline_state_stream.h>
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace dazzle {

namespace detail {

namespace {

D3D12_SHADER_BYTECODE bytecode(const Shader &shader)
{
  return {shader.code().data(), shader.code().size()};
}

D3D12_RENDER_TARGET_BLEND_DESC blend_desc(const ColorOutput &output)
{
  D3D12_RENDER_TARGET_BLEND_DESC desc{
    .BlendEnable = output.blend != Blend::none,
    .SrcBlend = D3D12_BLEND_ONE,
    .DestBlend = D3D12_BLEND_ZERO,
    .BlendOp = D3D12_BLEND_OP_ADD,
    .SrcBlendAlpha = D3D12_BLEND_ONE,
    .DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA,
    .BlendOpAlpha = D3D12_BLEND_OP_ADD,
    .LogicOp = D3D12_LOGIC_OP_NOOP,
    .RenderTargetWriteMask = output.write_mask,
  };
  switch (output.blend) {
  case Blend::none:
    desc.DestBlendAlpha = D3D12_BLEND_ZERO;
    break;
  case Blend::alpha:
    desc.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    desc.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    break;
  case Blend::premultiplied:
    desc.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    break;
  case Blend::add:
    desc.DestBlend = D3D12_BLEND_ONE;
    desc.DestBlendAlpha = D3D12_BLEND_ONE;
    break;
  case Blend::multiply:
    desc.SrcBlend = D3D12_BLEND_DEST_COLOR;
    desc.SrcBlendAlpha = D3D12_BLEND_DEST_ALPHA;
    desc.DestBlendAlpha = D3D12_BLEND_ZERO;
    break;
  }
  if (output.lowers_alpha) {
    desc.SrcBlendAlpha = D3D12_BLEND_ZERO;
    desc.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
  }
  return desc;
}

D3D12_DEPTH_STENCILOP_DESC stencil_desc(const StencilFace &face)
{
  // Direct3D uses the same order, starting at 1.
  auto operation = [](StencilOperation value) {
    constexpr D3D12_STENCIL_OP operations[] = {
      D3D12_STENCIL_OP_KEEP,
      D3D12_STENCIL_OP_ZERO,
      D3D12_STENCIL_OP_REPLACE,
      D3D12_STENCIL_OP_INCR_SAT,
      D3D12_STENCIL_OP_DECR_SAT,
      D3D12_STENCIL_OP_INVERT,
      D3D12_STENCIL_OP_INCR,
      D3D12_STENCIL_OP_DECR,
    };
    return operations[static_cast<u32>(value)];
  };
  return {operation(face.fail), operation(face.depth_fail), operation(face.pass), native_compare(face.compare)};
}

struct TopologyPair {
  D3D12_PRIMITIVE_TOPOLOGY_TYPE type;
  D3D_PRIMITIVE_TOPOLOGY list;
};

TopologyPair topology_pair(Topology topology)
{
  switch (topology) {
  case Topology::triangle_strip:
    return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP};
  case Topology::lines:
    return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE, D3D_PRIMITIVE_TOPOLOGY_LINELIST};
  case Topology::line_strip:
    return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE, D3D_PRIMITIVE_TOPOLOGY_LINESTRIP};
  case Topology::points:
    return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT, D3D_PRIMITIVE_TOPOLOGY_POINTLIST};
  default:
    return {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST};
  }
}

// Two different 64-bit FNV-1a hashes side by side. They name pipelines in the cache, so they have to stay the same
// from run to run, which std::hash does not promise.
class Hash {
public:
  void add(std::span<const std::byte> bytes)
  {
    for (auto value : bytes) {
      low_ = (low_ ^ static_cast<u64>(value)) * 0x100000001b3;
      high_ = (high_ ^ static_cast<u64>(value)) * 0x10000000233;
    }
  }

  template <class T>
  void value(const T &item)
  {
    static_assert(std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>);
    add(std::as_bytes(std::span(&item, 1)));
  }

  void text(std::string_view text)
  {
    value(text.size());
    add(std::as_bytes(std::span(text)));
  }

  void shader(const Shader &shader)
  {
    value(shader.code().size());
    add(shader.code());
  }

  std::wstring name() const
  {
    return std::format(L"{:016x}{:016x}", high_, low_);
  }

private:
  u64 low_ = 0xcbf29ce484222325;
  u64 high_ = 0x9ae16a3b2f90404f;
};

std::wstring cache_name(const PipelineBuild &build)
{
  Hash hash;
  if (!build.is_graphics) {
    hash.text("compute");
    hash.shader(build.compute.compute);
    return hash.name();
  }
  auto &desc = build.graphics;
  for (auto *shader : {&desc.vertex, &desc.amplification, &desc.mesh, &desc.pixel}) {
    hash.shader(*shader);
  }
  hash.value(desc.inputs.size());
  for (auto &input : desc.inputs) {
    hash.text(input.semantic);
    hash.value(input.semantic_index);
    hash.value(input.format);
    hash.value(input.slot);
    hash.value(input.offset);
    hash.value(input.per_instance);
  }
  hash.value(desc.colors.size());
  for (auto &color : desc.colors) {
    hash.value(color.format);
    hash.value(color.blend);
    hash.value(color.write_mask);
    hash.value(color.lowers_alpha);
  }
  for (auto *face : {&desc.stencil_front, &desc.stencil_back}) {
    hash.value(face->compare);
    hash.value(face->fail);
    hash.value(face->depth_fail);
    hash.value(face->pass);
  }
  for (bool flag :
    {desc.depth_write,
      desc.depth_clip,
      desc.stencil,
      desc.front_counter_clockwise,
      desc.wireframe,
      desc.conservative,
      desc.alpha_to_coverage}) {
    hash.value(flag);
  }
  hash.value(desc.depth);
  hash.value(desc.depth_compare);
  hash.value(desc.depth_bias);
  hash.value(desc.depth_bias_slope);
  hash.value(desc.stencil_read_mask);
  hash.value(desc.stencil_write_mask);
  hash.value(desc.topology);
  hash.value(desc.cull);
  hash.value(desc.samples);
  return hash.name();
}

// Fill what vertex and mesh pipelines have in common.
template <class Stream>
void fill_stream(Stream &stream, const GraphicsPipelineDesc &desc, ID3D12RootSignature *root)
{
  stream.pRootSignature = root;
  stream.PS = bytecode(desc.pixel);
  stream.PrimitiveTopologyType = topology_pair(desc.topology).type;

  CD3DX12_BLEND_DESC blend(D3D12_DEFAULT);
  blend.AlphaToCoverageEnable = desc.alpha_to_coverage;
  blend.IndependentBlendEnable = TRUE;
  D3D12_RT_FORMAT_ARRAY formats{};
  formats.NumRenderTargets = static_cast<UINT>(desc.colors.size());
  for (std::size_t i = 0; i < desc.colors.size(); ++i) {
    blend.RenderTarget[i] = blend_desc(desc.colors[i]);
    formats.RTFormats[i] = native_format(desc.colors[i].format).view;
  }
  stream.BlendState = blend;
  stream.RTVFormats = formats;

  CD3DX12_DEPTH_STENCIL_DESC1 depth(D3D12_DEFAULT);
  depth.DepthEnable = desc.depth != Format::none;
  depth.DepthWriteMask = desc.depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
  depth.DepthFunc = native_compare(desc.depth_compare);
  depth.StencilEnable = desc.stencil;
  depth.StencilReadMask = desc.stencil_read_mask;
  depth.StencilWriteMask = desc.stencil_write_mask;
  depth.FrontFace = stencil_desc(desc.stencil_front);
  depth.BackFace = stencil_desc(desc.stencil_back);
  stream.DepthStencilState = depth;
  stream.DSVFormat = native_format(desc.depth).depth;

  CD3DX12_RASTERIZER_DESC raster(D3D12_DEFAULT);
  raster.FillMode = desc.wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
  raster.CullMode = static_cast<D3D12_CULL_MODE>(static_cast<u32>(desc.cull) + 1);
  raster.FrontCounterClockwise = desc.front_counter_clockwise;
  raster.DepthBias = desc.depth_bias;
  raster.SlopeScaledDepthBias = desc.depth_bias_slope;
  raster.DepthClipEnable = desc.depth_clip;
  raster.MultisampleEnable = desc.samples > 1;
  raster.ConservativeRaster = desc.conservative ? D3D12_CONSERVATIVE_RASTERIZATION_MODE_ON
                                                : D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
  stream.RasterizerState = raster;
  stream.SampleDesc = DXGI_SAMPLE_DESC{desc.samples, 0};
}

} // namespace

PipelineStatus wait_for_build(const PipelineBuild &build)
{
  build.status.wait(PipelineStatus::compiling);
  return build.status;
}

void DeviceState::open_library()
{
  if (options.pipeline_cache.empty()) {
    return;
  }
  auto *creator = device.Get();
  std::ifstream file(std::filesystem::path(wide(options.pipeline_cache)), std::ios::binary | std::ios::ate);
  if (file) {
    library_data.resize(static_cast<std::size_t>(file.tellg()));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(library_data.data()), static_cast<std::streamsize>(library_data.size()));
    auto read = file ? creator->CreatePipelineLibrary(library_data.data(), library_data.size(), IID_PPV_ARGS(&library))
                     : E_FAIL;
    if (SUCCEEDED(read)) {
      return;
    }
    // Another driver or a damaged file. Starting over is all there is to do.
    library_data.clear();
  }
  if (FAILED(creator->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&library)))) {
    log(LogLevel::info, "This driver cannot keep a pipeline cache");
  }
}

Result<void> DeviceState::save_library()
{
  std::scoped_lock lock(pipeline_mutex);
  if (!library || !library_changed) {
    return {};
  }
  std::vector<char> bytes(library->GetSerializedSize());
  if (auto result = check(library->Serialize(bytes.data(), bytes.size())); !result) {
    return result;
  }
  // Write beside it first, so that a crash cannot leave half a file.
  std::filesystem::path path(wide(options.pipeline_cache));
  auto temporary = path;
  temporary += L".new";
  {
    std::ofstream file(temporary, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
      return fail(Errc::io_error);
    }
  }
  std::error_code error;
  std::filesystem::rename(temporary, path, error);
  if (error) {
    return fail(error);
  }
  library_changed = false;
  return {};
}

void DeviceState::compile(PipelineBuild &build)
{
  CD3DX12_PIPELINE_STATE_STREAM2 vertex;
  CD3DX12_PIPELINE_MESH_STATE_STREAM mesh;

  struct ComputeStream {
    CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE root;
    CD3DX12_PIPELINE_STATE_STREAM_CS shader;
  } compute;

  std::vector<D3D12_INPUT_ELEMENT_DESC> inputs;
  D3D12_PIPELINE_STATE_STREAM_DESC stream{};
  std::string_view name = build.compute.name;
  if (!build.is_graphics) {
    compute.root = root.Get();
    compute.shader = bytecode(build.compute.compute);
    stream = {sizeof(compute), &compute};
  } else {
    auto &desc = build.graphics;
    name = desc.name;
    build.topology = topology_pair(desc.topology).list;
    if (desc.mesh) {
      fill_stream(mesh, desc, root.Get());
      mesh.AS = bytecode(desc.amplification);
      mesh.MS = bytecode(desc.mesh);
      stream = {sizeof(mesh), &mesh};
    } else {
      fill_stream(vertex, desc, root.Get());
      vertex.VS = bytecode(desc.vertex);
      for (auto &input : desc.inputs) {
        inputs.push_back({
          input.semantic.c_str(),
          input.semantic_index,
          native_format(input.format).view,
          input.slot,
          input.offset,
          input.per_instance ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                             : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
          input.per_instance ? 1u : 0u,
        });
      }
      vertex.InputLayout = D3D12_INPUT_LAYOUT_DESC{inputs.data(), static_cast<UINT>(inputs.size())};
      stream = {sizeof(vertex), &vertex};
    }
  }

  std::wstring key;
  HRESULT made = E_FAIL;
  if (library) {
    key = cache_name(build);
    std::scoped_lock lock(pipeline_mutex);
    made = library->LoadPipeline(key.c_str(), &stream, IID_PPV_ARGS(&build.state));
  }
  if (FAILED(made)) {
    made = device->CreatePipelineState(&stream, IID_PPV_ARGS(&build.state));
    if (SUCCEEDED(made) && library) {
      std::scoped_lock lock(pipeline_mutex);
      library_changed |= SUCCEEDED(library->StorePipeline(key.c_str(), build.state.Get()));
    }
  }
  if (FAILED(made)) {
    auto error = native_error(made);
    bool other_cause = error == Errc::device_lost || error == Errc::out_of_memory;
    build.error = other_cause ? error : make_error_code(Errc::invalid_shader);
    log_format(LogLevel::error, "Pipeline {} failed: {}", name, build.error.message());
  } else {
    build.state->SetName(wide(name).c_str());
  }
  build.status = SUCCEEDED(made) ? PipelineStatus::ready : PipelineStatus::failed;
  build.status.notify_all();
}

Result<Pipeline> DeviceState::add_pipeline(std::shared_ptr<PipelineBuild> build)
{
  auto handle = pipelines.add({build});
  if (!handle) {
    return fail(Errc::out_of_memory);
  }
  if (!options.workers) {
    compile(*build);
    if (build->status == PipelineStatus::failed) {
      PipelineObject failed;
      pipelines.remove(handle, failed);
      return fail(build->error);
    }
    return handle;
  }

  struct Job {
    DeviceState *device;
    std::shared_ptr<PipelineBuild> build;
  };

  ++compiling;
  auto run = [](void *data) {
    std::unique_ptr<Job> job(static_cast<Job *>(data));
    job->device->compile(*job->build);
    job->build.reset();
    // The Device may go as soon as this reaches zero, which its destructor looks at under the lock.
    std::scoped_lock lock(job->device->compile_mutex);
    --job->device->compiling;
    job->device->compiled.notify_all();
  };
  options.workers.post(options.workers.context, run, new Job{this, std::move(build)});
  return handle;
}

Result<void> DeviceState::replace_pipeline(Pipeline handle, std::shared_ptr<PipelineBuild> build)
{
  compile(*build);
  if (build->status == PipelineStatus::failed) {
    return fail(build->error);
  }
  std::shared_ptr<PipelineBuild> old;
  {
    auto *object = pipelines.find(handle);
    require(object, "This pipeline was destroyed or never existed");
    std::scoped_lock lock(pipeline_mutex);
    old = std::exchange(object->build, std::move(build));
  }
  wait_for_build(*old);
  retire({.object = old->state});
  return {};
}

std::shared_ptr<PipelineBuild> DeviceState::pipeline(Pipeline handle)
{
  auto *object = pipelines.find(handle);
  require(object, "This pipeline was destroyed or never existed");
  std::scoped_lock lock(pipeline_mutex);
  return object->build;
}

namespace {

Result<std::shared_ptr<PipelineBuild>> prepare(const DeviceState &device, const GraphicsPipelineDesc &desc)
{
  bool stages = desc.mesh ? !desc.vertex : desc.vertex && !desc.amplification;
  if (!stages || desc.colors.size() > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT) {
    return fail(Errc::invalid_argument);
  }
  if (desc.mesh && !device.capabilities.mesh_shaders) {
    return fail(Errc::unsupported_feature);
  }
  auto build = std::make_shared<PipelineBuild>();
  build->graphics = desc;
  build->is_graphics = true;
  return build;
}

Result<std::shared_ptr<PipelineBuild>> prepare(const DeviceState &, const ComputePipelineDesc &desc)
{
  if (!desc.compute) {
    return fail(Errc::invalid_argument);
  }
  auto build = std::make_shared<PipelineBuild>();
  build->compute = desc;
  return build;
}

} // namespace

} // namespace detail

Shader::Shader(std::span<const std::byte> code)
    : code_(std::make_shared<const std::vector<std::byte>>(code.begin(), code.end()))
{
}

std::span<const std::byte> Shader::code() const noexcept
{
  return code_ ? std::span<const std::byte>(*code_) : std::span<const std::byte>();
}

Result<Shader> Shader::load(std::string_view name)
{
  std::filesystem::path path(detail::wide(name));
  if (path.extension() != L".cso") {
    path += L".cso";
  }
  if (!path.is_absolute()) {
    std::wstring program(32768, L'\0');
    program.resize(GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size())));
    path = std::filesystem::path(program).parent_path() / L"shaders" / path;
  }
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    detail::log_format(LogLevel::error, "Shader {} was not found", name);
    return fail(Errc::not_found);
  }
  std::vector<std::byte> bytes(static_cast<std::size_t>(file.tellg()));
  file.seekg(0);
  file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  if (!file || bytes.empty()) {
    return fail(Errc::io_error);
  }
  return Shader(bytes);
}

Result<Pipeline> Device::create_pipeline(const GraphicsPipelineDesc &desc)
{
  return detail::prepare(*state_, desc).and_then([&](auto build) {
    return state_->add_pipeline(std::move(build));
  });
}

Result<Pipeline> Device::create_pipeline(const ComputePipelineDesc &desc)
{
  return detail::prepare(*state_, desc).and_then([&](auto build) {
    return state_->add_pipeline(std::move(build));
  });
}

Result<void> Device::reload(Pipeline pipeline, const GraphicsPipelineDesc &desc)
{
  return detail::prepare(*state_, desc).and_then([&](auto build) {
    return state_->replace_pipeline(pipeline, std::move(build));
  });
}

Result<void> Device::reload(Pipeline pipeline, const ComputePipelineDesc &desc)
{
  return detail::prepare(*state_, desc).and_then([&](auto build) {
    return state_->replace_pipeline(pipeline, std::move(build));
  });
}

void Device::destroy(Pipeline pipeline)
{
  detail::PipelineObject object;
  if (!state_->pipelines.remove(pipeline, object)) {
    return;
  }
  detail::wait_for_build(*object.build);
  state_->retire({.object = object.build->state});
}

PipelineStatus Device::status(Pipeline pipeline) const
{
  return state_->pipeline(pipeline)->status;
}

PipelineStatus Device::wait(Pipeline pipeline) const
{
  return detail::wait_for_build(*state_->pipeline(pipeline));
}

u32 Device::pipelines_compiling() const noexcept
{
  return state_->compiling;
}

Result<void> Device::save_pipeline_cache()
{
  return state_->save_library();
}

} // namespace dazzle
