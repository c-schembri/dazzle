#pragma once

#include "native.hpp"
#include <dazzle/gpu/resource.hpp>

namespace dazzle::detail {

/// How Direct3D names one Format in each place.
struct NativeFormat {
  /// For sampling and drawing.
  DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
  /// For resources that need views of several formats.
  DXGI_FORMAT typeless = DXGI_FORMAT_UNKNOWN;
  /// For writing from shaders, which cannot convert to sRGB.
  DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
  FormatInfo info;
};

const NativeFormat &native_format(Format format) noexcept;

D3D12_COMPARISON_FUNC native_compare(Compare compare) noexcept;

} // namespace dazzle::detail
