#pragma once

#include <dazzle/types.hpp>
#include <memory>
#include <type_traits>

namespace dazzle {

/// Threads that the program lends to Dazzle, so that every library shares one set. Fill it in to use your own job
/// system, or take one from a ThreadPool. Copies name the same threads, which must outlive whatever uses them.
struct Workers {
  /// Run job(data) soon on any worker. Must accept calls from every thread, workers included, and never run the job
  /// before returning.
  void (*post)(void *context, void (*job)(void *data), void *data) = nullptr;
  void *context = nullptr;
  /// How many jobs can run at once.
  u32 count = 0;

  explicit operator bool() const noexcept
  {
    return post && count;
  }
};

namespace detail {

void parallel_for(const Workers &workers, u32 count, void (*body)(void *data, u32 index), void *data);

} // namespace detail

/// Call body(index) for every index below count and return when all are done. The calling thread helps, so this also
/// works without workers and from inside a job. Calls may overlap and come in any order.
template <class F>
void parallel_for(const Workers &workers, u32 count, F &&body)
{
  using Body = std::remove_reference_t<F>;
  detail::parallel_for(
    workers,
    count,
    [](void *data, u32 index) {
      (*static_cast<Body *>(data))(index);
    },
    const_cast<std::remove_const_t<Body> *>(&body));
}

/// A plain set of threads for programs without a job system. Jobs start in the order they were posted.
class ThreadPool {
public:
  /// Zero uses one thread less than the processor has.
  explicit ThreadPool(u32 threads = 0);
  /// Finishes every posted job first.
  ~ThreadPool();

  ThreadPool(const ThreadPool &) = delete;
  ThreadPool &operator=(const ThreadPool &) = delete;

  Workers workers() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace dazzle
