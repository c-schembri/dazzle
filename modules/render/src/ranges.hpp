#pragma once

#include <dazzle/types.hpp>
#include <map>
#include <optional>

namespace dazzle::detail {

/// Hands out parts of a buffer. Neighbouring free parts grow together again.
class Ranges {
public:
  explicit Ranges(u32 size)
  {
    free_.emplace(0, size);
  }

  std::optional<u32> take(u32 size);
  void give(u32 first, u32 size);

private:
  /// Sizes by where they begin.
  std::map<u32, u32> free_;
};

} // namespace dazzle::detail
