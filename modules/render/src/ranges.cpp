#include "ranges.hpp"
#include <iterator>

namespace dazzle::detail {

std::optional<u32> Ranges::take(u32 size)
{
  for (auto place = free_.begin(); place != free_.end(); ++place) {
    auto [first, available] = *place;
    if (available < size) {
      continue;
    }
    free_.erase(place);
    if (available > size) {
      free_.emplace(first + size, available - size);
    }
    return first;
  }
  return std::nullopt;
}

void Ranges::give(u32 first, u32 size)
{
  auto next = free_.lower_bound(first);
  if (next != free_.end() && first + size == next->first) {
    size += next->second;
    next = free_.erase(next);
  }
  if (next != free_.begin()) {
    auto before = std::prev(next);
    if (before->first + before->second == first) {
      before->second += size;
      return;
    }
  }
  free_.emplace(first, size);
}

} // namespace dazzle::detail
