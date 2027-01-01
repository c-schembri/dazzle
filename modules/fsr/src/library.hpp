#pragma once

#include <dazzle/gpu/device.hpp>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <string>
#include <vector>
// These need the headers above.
#include <api/include/dx12/ffx_api_dx12.h>
#include <framegeneration/include/dx12/ffx_api_framegeneration_dx12.h>
#include <framegeneration/include/ffx_framegeneration.h>
#include <upscalers/include/ffx_upscale.h>

namespace dazzle::detail {

/// The functions of amd_fidelityfx_loader_dx12.dll.
struct FsrLibrary {
  PfnFfxCreateContext create = nullptr;
  PfnFfxDestroyContext destroy = nullptr;
  PfnFfxConfigure configure = nullptr;
  PfnFfxQuery query = nullptr;
  PfnFfxDispatch dispatch = nullptr;

  /// Null if it is not next to the program. There is only one, which tests may change.
  static FsrLibrary *load();
  /// Whether this device has any version of an effect, named by the type of its description.
  bool supports(Device &device, u64 effect) const;
  std::string version(ffxContext &context) const;
};

/// Log a failure and return whether there was none.
bool fsr_checked(ffxReturnCode_t code, const char *what);
/// For the debug output of the libraries.
void fsr_message(uint32_t type, const wchar_t *message);

/// In the state that Dazzle brings sampled textures into for passes of the graphics queue.
FfxApiResource fsr_resource(
  const Device &device,
  Texture texture,
  u32 state = FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);

/// Contexts that frames on the GPU may still use.
class FsrRetired {
public:
  void add(ffxContext context);
  /// Call once for each frame.
  void collect(const FsrLibrary &library);
  /// The GPU must be idle.
  void clear(const FsrLibrary &library);

private:
  struct Entry {
    ffxContext context;
    u32 age;
  };

  std::vector<Entry> entries_;
};

} // namespace dazzle::detail
