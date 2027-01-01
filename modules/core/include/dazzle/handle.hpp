#pragma once

#include <dazzle/types.hpp>
#include <compare>

namespace dazzle {

/// Names an object that a Device owns. Copying a handle copies the name, not the object. A handle stops being valid
/// when its object is destroyed, even if the place is used again.
template <class Tag>
struct Handle {
  u32 index = 0;
  /// Odd for live objects. Zero means no object.
  u32 generation = 0;

  explicit operator bool() const noexcept
  {
    return generation != 0;
  }

  friend bool operator==(const Handle &, const Handle &) = default;
};

} // namespace dazzle
