#pragma once

#include <dazzle/types.hpp>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <new>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

namespace dazzle {

/// A list of plain values that keeps the first few inside itself, so that the short lists of each frame never ask the
/// heap. Longer ones do.
template <class T, u32 room>
class List {
  static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= alignof(std::max_align_t));

public:
  using value_type = T;
  using iterator = T *;
  using const_iterator = const T *;

  List() noexcept = default;

  List(std::initializer_list<T> values) : List(values.begin(), values.end())
  {
  }

  template <std::forward_iterator I>
  List(I first, I last)
  {
    insert(end(), first, last);
  }

  template <std::ranges::contiguous_range R>
    requires(!std::is_same_v<std::remove_cvref_t<R>, List> && std::is_same_v<std::ranges::range_value_t<R>, T>)
  List(const R &values) : List(std::ranges::data(values), std::ranges::data(values) + std::ranges::size(values))
  {
  }

  List(const List &other) : List(other.begin(), other.end())
  {
  }

  List(List &&other) noexcept
  {
    take(other);
  }

  List &operator=(const List &other)
  {
    if (this != &other) {
      clear();
      insert(end(), other.begin(), other.end());
    }
    return *this;
  }

  List &operator=(List &&other) noexcept
  {
    if (this != &other) {
      std::free(grown_);
      take(other);
    }
    return *this;
  }

  ~List()
  {
    std::free(grown_);
  }

  void push_back(const T &value)
  {
    emplace_back(value);
  }

  template <class... Arguments>
  T &emplace_back(Arguments &&...arguments)
  {
    // Made first, because it may come from this list.
    T value{std::forward<Arguments>(arguments)...};
    reserve(size_ + 1);
    return *::new (static_cast<void *>(data() + size_++)) T(value);
  }

  /// Only at the end. The values must not come from this list.
  template <std::forward_iterator I>
  void insert([[maybe_unused]] const_iterator place, I first, I last)
  {
    reserve(size_ + static_cast<u32>(std::distance(first, last)));
    for (; first != last; ++first) {
      ::new (static_cast<void *>(data() + size_++)) T(*first);
    }
  }

  /// The values must not come from this list.
  template <std::forward_iterator I>
  void assign(I first, I last)
  {
    clear();
    insert(end(), first, last);
  }

  void reserve(u32 count)
  {
    if (count <= capacity_) {
      return;
    }
    auto wanted = capacity_ * 2 > count ? capacity_ * 2 : count;
    auto *memory = std::malloc(wanted * sizeof(T));
    if (!memory) {
      std::abort();
    }
    std::memcpy(memory, data(), size_ * sizeof(T));
    std::free(grown_);
    grown_ = memory;
    capacity_ = wanted;
  }

  void clear() noexcept
  {
    size_ = 0;
  }

  T *data() noexcept
  {
    return std::launder(reinterpret_cast<T *>(grown_ ? static_cast<std::byte *>(grown_) : inside_));
  }

  const T *data() const noexcept
  {
    return const_cast<List *>(this)->data();
  }

  std::size_t size() const noexcept
  {
    return size_;
  }

  bool empty() const noexcept
  {
    return !size_;
  }

  T *begin() noexcept
  {
    return data();
  }

  T *end() noexcept
  {
    return data() + size_;
  }

  const T *begin() const noexcept
  {
    return data();
  }

  const T *end() const noexcept
  {
    return data() + size_;
  }

  T &operator[](std::size_t index) noexcept
  {
    return data()[index];
  }

  const T &operator[](std::size_t index) const noexcept
  {
    return data()[index];
  }

  T &back() noexcept
  {
    return data()[size_ - 1];
  }

private:
  void take(List &other) noexcept
  {
    grown_ = std::exchange(other.grown_, nullptr);
    capacity_ = std::exchange(other.capacity_, room);
    size_ = std::exchange(other.size_, 0);
    if (!grown_) {
      std::memcpy(inside_, other.inside_, size_ * sizeof(T));
    }
  }

  alignas(T) std::byte inside_[room * sizeof(T)];
  void *grown_ = nullptr;
  u32 size_ = 0;
  u32 capacity_ = room;
};

} // namespace dazzle
