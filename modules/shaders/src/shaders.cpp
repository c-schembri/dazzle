#include <dazzle/log.hpp>
#include <dazzle/shaders.hpp>
#include <windows.h>
#include <wrl/client.h>
#include <d3d12shader.h>
#include <dxcapi.h>
#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>

namespace dazzle {

namespace {

using Microsoft::WRL::ComPtr;

std::wstring wide(std::string_view text)
{
  auto length = static_cast<int>(text.size());
  std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), length, out.data(), static_cast<int>(out.size()));
  return out;
}

std::string narrow(std::wstring_view text)
{
  auto length = static_cast<int>(text.size());
  std::string out(WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
  return out;
}

// The compiler, or null if it is not there. Stays loaded until the program ends.
DxcCreateInstanceProc compiler_library()
{
  static const auto create = [] {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    path.resize(path.rfind(L'\\') + 1);
    path += L"dxcompiler.dll";
    auto library = LoadLibraryExW(
      path.c_str(),
      nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
      log(
        LogLevel::error,
        "dxcompiler.dll is missing beside the program. dazzle_deploy(<target> COMPILER) puts it there");
      return DxcCreateInstanceProc{};
    }
    return reinterpret_cast<DxcCreateInstanceProc>(
      reinterpret_cast<void *>(GetProcAddress(library, "DxcCreateInstance")));
  }();
  return create;
}

template <class T>
Result<ComPtr<T>> make_tool(REFCLSID id)
{
  auto create = compiler_library();
  if (!create) {
    return fail(Errc::not_found);
  }
  ComPtr<T> tool;
  if (auto made = create(id, IID_PPV_ARGS(&tool)); FAILED(made)) {
    return fail(detail::native_error(made));
  }
  return tool;
}

// Opens included files and remembers their names.
class Includes final : public IDxcIncludeHandler {
public:
  Includes(IDxcUtils &utils, std::vector<std::string> &files) : utils_(utils), files_(files)
  {
  }

  HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR name, IDxcBlob **out) override
  {
    ComPtr<IDxcBlobEncoding> blob;
    auto loaded = utils_.LoadFile(name, nullptr, &blob);
    if (FAILED(loaded)) {
      *out = nullptr;
      return loaded;
    }
    auto path = narrow(std::filesystem::path(name).lexically_normal().wstring());
    if (std::ranges::find(files_, path) == files_.end()) {
      files_.push_back(path);
    }
    *out = blob.Detach();
    return S_OK;
  }

  // Lives on the stack of the function that compiles, so nobody counts.
  ULONG STDMETHODCALLTYPE AddRef() override
  {
    return 1;
  }

  ULONG STDMETHODCALLTYPE Release() override
  {
    return 1;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
  {
    if (id == __uuidof(IDxcIncludeHandler) || id == __uuidof(IUnknown)) {
      *out = this;
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

private:
  IDxcUtils &utils_;
  std::vector<std::string> &files_;
};

std::wstring profile_of(std::string_view entry)
{
  constexpr std::string_view stages[] = {"VS", "PS", "CS", "MS", "AS"};
  constexpr std::wstring_view profiles[] = {L"vs", L"ps", L"cs", L"ms", L"as"};
  for (std::size_t i = 0; i < std::size(stages); ++i) {
    if (entry.ends_with(stages[i])) {
      return std::wstring(profiles[i]) + L"_6_6";
    }
  }
  return entry.ends_with("RT") ? L"lib_6_6" : L"";
}

i64 file_time(const std::string &path)
{
  std::error_code error;
  auto time = std::filesystem::last_write_time(std::filesystem::path(wide(path)), error);
  return error ? 0 : time.time_since_epoch().count();
}

std::vector<ShaderParameter> parameters(ID3D12ShaderReflection &reflection, UINT count, bool inputs)
{
  std::vector<ShaderParameter> out;
  for (UINT i = 0; i < count; ++i) {
    D3D12_SIGNATURE_PARAMETER_DESC desc{};
    auto got = inputs ? reflection.GetInputParameterDesc(i, &desc) : reflection.GetOutputParameterDesc(i, &desc);
    if (SUCCEEDED(got)) {
      out.push_back({desc.SemanticName, desc.SemanticIndex, static_cast<u32>(std::popcount(desc.Mask))});
    }
  }
  return out;
}

} // namespace

Result<CompiledShader> compile_shader(const ShaderSource &source)
{
  auto profile = profile_of(source.entry);
  if (profile.empty()) {
    return fail(Errc::invalid_argument);
  }
  auto utils = make_tool<IDxcUtils>(CLSID_DxcUtils);
  auto compiler = make_tool<IDxcCompiler3>(CLSID_DxcCompiler);
  if (!utils || !compiler) {
    return fail(Errc::not_found);
  }
  auto path = std::filesystem::path(wide(source.file)).lexically_normal();
  ComPtr<IDxcBlobEncoding> text;
  if (FAILED((*utils)->LoadFile(path.c_str(), nullptr, &text))) {
    log(LogLevel::error, "Shader source " + source.file + " cannot be read");
    return fail(Errc::not_found);
  }

  std::vector<std::wstring> arguments{path.wstring(), L"-T", profile, L"-HV", L"2021"};
  if (!profile.starts_with(L"lib")) {
    arguments.insert(arguments.end(), {L"-E", wide(source.entry)});
  }
  for (auto &define : source.defines) {
    arguments.insert(arguments.end(), {L"-D", wide(define)});
  }
  for (auto &include : source.includes) {
    arguments.insert(arguments.end(), {L"-I", wide(include)});
  }
  if (source.debug) {
    arguments.insert(arguments.end(), {L"-Zi", L"-Qembed_debug", L"-Od"});
  } else {
    arguments.push_back(L"-O3");
  }
  std::vector<LPCWSTR> pointers;
  for (auto &argument : arguments) {
    pointers.push_back(argument.c_str());
  }

  CompiledShader out;
  out.files.push_back(narrow(path.wstring()));
  Includes includes(*utils->Get(), out.files);
  DxcBuffer buffer{text->GetBufferPointer(), text->GetBufferSize(), DXC_CP_ACP};
  ComPtr<IDxcResult> result;
  auto ran = (*compiler)->Compile(
    &buffer,
    pointers.data(),
    static_cast<UINT32>(pointers.size()),
    &includes,
    IID_PPV_ARGS(&result));
  if (FAILED(ran)) {
    return fail(detail::native_error(ran));
  }
  ComPtr<IDxcBlobUtf8> messages;
  if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&messages), nullptr)) && messages) {
    out.messages.assign(messages->GetStringPointer(), messages->GetStringLength());
  }
  HRESULT status = E_FAIL;
  result->GetStatus(&status);
  if (!out.messages.empty()) {
    log(FAILED(status) ? LogLevel::error : LogLevel::warning, out.messages);
  }
  ComPtr<IDxcBlob> code;
  if (FAILED(status) || FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&code), nullptr)) || !code) {
    return fail(Errc::invalid_shader);
  }
  out.shader = Shader(std::span(static_cast<const std::byte *>(code->GetBufferPointer()), code->GetBufferSize()));
  return out;
}

Result<ShaderInfo> inspect_shader(const Shader &shader)
{
  auto utils = make_tool<IDxcUtils>(CLSID_DxcUtils);
  if (!utils) {
    return fail(utils.error());
  }
  DxcBuffer buffer{shader.code().data(), shader.code().size(), DXC_CP_ACP};
  ComPtr<ID3D12ShaderReflection> reflection;
  if (!shader || FAILED((*utils)->CreateReflection(&buffer, IID_PPV_ARGS(&reflection)))) {
    return fail(Errc::invalid_shader);
  }
  D3D12_SHADER_DESC desc{};
  reflection->GetDesc(&desc);
  ShaderInfo info;
  info.instructions = desc.InstructionCount;
  reflection->GetThreadGroupSize(&info.group[0], &info.group[1], &info.group[2]);
  info.inputs = parameters(*reflection.Get(), desc.InputParameters, true);
  info.outputs = parameters(*reflection.Get(), desc.OutputParameters, false);
  for (UINT i = 0; i < desc.BoundResources; ++i) {
    D3D12_SHADER_INPUT_BIND_DESC binding{};
    if (FAILED(reflection->GetResourceBindingDesc(i, &binding)) || binding.Type != D3D_SIT_CBUFFER) {
      continue;
    }
    auto *block = reflection->GetConstantBufferByName(binding.Name);
    D3D12_SHADER_BUFFER_DESC layout{};
    block->GetDesc(&layout);
    ShaderConstants constants{binding.Name, binding.BindPoint, binding.Space, layout.Size, {}};
    for (UINT j = 0; j < layout.Variables; ++j) {
      auto *variable = block->GetVariableByIndex(j);
      D3D12_SHADER_VARIABLE_DESC member{};
      variable->GetDesc(&member);
      auto *type = variable->GetType();
      D3D12_SHADER_TYPE_DESC type_desc{};
      type->GetDesc(&type_desc);
      // ConstantBuffer<T> shows up as a single member with everything inside.
      if (layout.Variables == 1 && type_desc.Members) {
        constants.size = member.Size;
        for (UINT k = 0; k < type_desc.Members; ++k) {
          D3D12_SHADER_TYPE_DESC inner{};
          type->GetMemberTypeByIndex(k)->GetDesc(&inner);
          constants.members.push_back({type->GetMemberTypeName(k), inner.Offset, 0});
        }
        for (std::size_t k = 0; k < constants.members.size(); ++k) {
          auto end = k + 1 < constants.members.size() ? constants.members[k + 1].offset : member.Size;
          constants.members[k].size = end - constants.members[k].offset;
        }
      } else {
        constants.members.push_back({member.Name, member.StartOffset, member.Size});
      }
    }
    info.constants.push_back(std::move(constants));
  }
  return info;
}

void ShaderWatcher::add(const std::vector<std::string> &files)
{
  for (auto &path : files) {
    auto known = std::ranges::find(files_, path, &File::path);
    if (known == files_.end()) {
      files_.push_back({path, file_time(path)});
    } else {
      known->time = file_time(path);
    }
  }
}

bool ShaderWatcher::changed()
{
  bool any = false;
  for (auto &file : files_) {
    auto time = file_time(file.path);
    if (!time || time == file.time) {
      continue;
    }
    // An editor may still be writing.
    if (std::ifstream(std::filesystem::path(wide(file.path)))) {
      file.time = time;
      any = true;
    }
  }
  return any;
}

} // namespace dazzle
