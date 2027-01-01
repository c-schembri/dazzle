#include "state.hpp"
#include <dazzle/gpu/residency.hpp>
#include <algorithm>

namespace dazzle {

u64 Device::memory(Texture texture) const
{
  auto *allocation = state_->texture(texture).allocation.Get();
  return allocation ? allocation->GetSize() : 0;
}

Residency::Residency(Device &device, u64 limit) noexcept : device_(&device), limit_(limit)
{
}

Residency::Entry &Residency::find(Texture texture)
{
  auto found = std::ranges::find(entries_, texture, &Entry::texture);
  detail::require(found != entries_.end(), "This texture was not added to the Residency");
  return *found;
}

void Residency::add(Texture texture)
{
  detail::require(device_->description(texture).evictable, "This texture was not created as evictable");
  entries_.push_back({.texture = texture, .size = device_->memory(texture), .used = frame_});
}

Result<void> Residency::remove(Texture texture)
{
  auto &entry = find(texture);
  Result<void> result;
  if (!entry.resident) {
    result = device_->make_resident(texture);
  }
  entry = entries_.back();
  entries_.pop_back();
  return result;
}

Result<void> Residency::use(Texture texture)
{
  auto &entry = find(texture);
  entry.used = frame_;
  if (entry.resident) {
    return {};
  }
  auto result = device_->make_resident(texture);
  entry.resident = result.has_value();
  return result;
}

u32 Residency::update()
{
  u64 used = 0;
  auto limit = limit_;
  if (limit) {
    for (auto &entry : entries_) {
      used += entry.resident ? entry.size : 0;
    }
  } else {
    auto memory = device_->memory();
    used = memory.used;
    limit = memory.budget;
  }
  u32 count = 0;
  while (used > limit) {
    Entry *oldest = nullptr;
    for (auto &entry : entries_) {
      if (entry.resident && entry.used < frame_ && (!oldest || entry.used < oldest->used)) {
        oldest = &entry;
      }
    }
    if (!oldest) {
      break;
    }
    device_->evict(oldest->texture);
    oldest->resident = false;
    used -= std::min(used, oldest->size);
    ++count;
  }
  ++frame_;
  return count;
}

bool Residency::resident(Texture texture) const
{
  auto found = std::ranges::find(entries_, texture, &Entry::texture);
  return found != entries_.end() && found->resident;
}

} // namespace dazzle
