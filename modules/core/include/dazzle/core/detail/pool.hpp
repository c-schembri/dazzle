#pragma once

#include <dazzle/handle.hpp>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace dazzle::detail {

/// Objects behind handles. Addresses never move. find() takes no lock and may run during add() and remove() of other
/// objects.
template <class T, class Tag>
class Pool {
public:
  static constexpr u32 block_size = 256;
  static constexpr u32 block_limit = 4096;

  Pool() = default;
  Pool(const Pool &) = delete;
  Pool &operator=(const Pool &) = delete;

  ~Pool()
  {
    for (auto &block : blocks_) {
      delete block.load(std::memory_order_relaxed);
    }
  }

  /// Returns an empty handle when a million objects exist.
  Handle<Tag> add(T value)
  {
    std::scoped_lock lock(mutex_);
    u32 index = 0;
    if (!free_.empty()) {
      index = free_.back();
      free_.pop_back();
    } else {
      if (count_ == block_size * block_limit) {
        return {};
      }
      index = count_;
      if (index % block_size == 0) {
        blocks_[index / block_size].store(new Block, std::memory_order_release);
      }
      ++count_;
    }
    auto &slot = at(index);
    slot.value = std::move(value);
    auto generation = slot.generation.load(std::memory_order_relaxed) + 1;
    slot.generation.store(generation, std::memory_order_release);
    return {index, generation};
  }

  /// The object, or null for a stale or empty handle.
  T *find(Handle<Tag> handle) const noexcept
  {
    if (!(handle.generation & 1) || handle.index >= block_size * block_limit) {
      return nullptr;
    }
    auto *block = blocks_[handle.index / block_size].load(std::memory_order_acquire);
    if (!block) {
      return nullptr;
    }
    auto &slot = block->slots[handle.index % block_size];
    return slot.generation.load(std::memory_order_acquire) == handle.generation ? std::addressof(slot.value) : nullptr;
  }

  /// End the life of a handle at once, and give back what it named. The place is reused by later objects.
  bool remove(Handle<Tag> handle, T &out)
  {
    std::scoped_lock lock(mutex_);
    auto *value = find(handle);
    if (!value) {
      return false;
    }
    auto &slot = at(handle.index);
    slot.generation.store(handle.generation + 1, std::memory_order_release);
    out = std::move(*value);
    *value = T{};
    free_.push_back(handle.index);
    return true;
  }

  /// Visit every live object while no other thread adds or removes any.
  template <class F>
  void each(F &&visit)
  {
    std::scoped_lock lock(mutex_);
    for (u32 i = 0; i < count_; ++i) {
      auto &slot = at(i);
      auto generation = slot.generation.load(std::memory_order_relaxed);
      if (generation & 1) {
        visit(Handle<Tag>{i, generation}, slot.value);
      }
    }
  }

private:
  struct Slot {
    std::atomic<u32> generation = 0;
    T value{};
  };

  struct Block {
    std::array<Slot, block_size> slots;
  };

  Slot &at(u32 index)
  {
    return blocks_[index / block_size].load(std::memory_order_relaxed)->slots[index % block_size];
  }

  std::array<std::atomic<Block *>, block_limit> blocks_{};
  std::vector<u32> free_;
  std::mutex mutex_;
  u32 count_ = 0;
};

} // namespace dazzle::detail
