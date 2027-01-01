#include "library.hpp"
#include <dazzle/log.hpp>
#include <format>
#include <optional>

namespace dazzle::detail {

FsrLibrary *FsrLibrary::load()
{
  static auto loaded = []() -> std::optional<FsrLibrary> {
    // Never from the folder that the program was started in. The library itself needs the C++ runtime of the system.
    constexpr DWORD folders = LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
    auto *module = LoadLibraryExW(L"amd_fidelityfx_loader_dx12.dll", nullptr, folders);
    if (!module) {
      return std::nullopt;
    }
    auto find = [&]<class F>(F &function, const char *name) {
      function = reinterpret_cast<F>(GetProcAddress(module, name));
      return function != nullptr;
    };
    FsrLibrary out;
    bool complete = find(out.create, "ffxCreateContext") && find(out.destroy, "ffxDestroyContext") &&
      find(out.configure, "ffxConfigure") && find(out.query, "ffxQuery") && find(out.dispatch, "ffxDispatch");
    return complete ? std::optional(out) : std::nullopt;
  }();
  return loaded ? &*loaded : nullptr;
}

bool FsrLibrary::supports(Device &device, u64 effect) const
{
  u64 count = 0;
  ffxQueryDescGetVersions versions{
    .header = {.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS},
    .createDescType = effect,
    .device = device.native_device(),
    .outputCount = &count,
  };
  return query(nullptr, &versions.header) == FFX_API_RETURN_OK && count > 0;
}

std::string FsrLibrary::version(ffxContext &context) const
{
  ffxQueryGetProviderVersion provider{.header = {.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION}};
  bool known = query(&context, &provider.header) == FFX_API_RETURN_OK && provider.versionName;
  return known ? provider.versionName : "unknown";
}

bool fsr_checked(ffxReturnCode_t code, const char *what)
{
  if (code != FFX_API_RETURN_OK) {
    log(LogLevel::error, std::format("FSR failed to {}, with code {}", what, code));
  }
  return code == FFX_API_RETURN_OK;
}

void fsr_message(uint32_t type, const wchar_t *message)
{
  std::string text;
  for (auto *at = message; at && *at; ++at) {
    text += *at < 128 ? static_cast<char>(*at) : '?';
  }
  log(type == FFX_API_MESSAGE_TYPE_ERROR ? LogLevel::error : LogLevel::warning, "FSR: " + text);
}

FfxApiResource fsr_resource(const Device &device, Texture texture, u32 state)
{
  return texture ? ffxApiGetResourceDX12(static_cast<ID3D12Resource *>(device.native_resource(texture)), state)
                 : FfxApiResource{};
}

void FsrRetired::add(ffxContext context)
{
  if (context) {
    entries_.push_back({context, 0});
  }
}

void FsrRetired::collect(const FsrLibrary &library)
{
  // More than the frames that can be on their way at once.
  constexpr u32 safe_age = 8;
  std::erase_if(entries_, [&](Entry &entry) {
    bool old = ++entry.age > safe_age;
    if (old) {
      library.destroy(&entry.context, nullptr);
    }
    return old;
  });
}

void FsrRetired::clear(const FsrLibrary &library)
{
  for (auto &entry : entries_) {
    library.destroy(&entry.context, nullptr);
  }
  entries_.clear();
}

} // namespace dazzle::detail
