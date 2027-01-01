#include <dazzle/result.hpp>
#include <dazzle/workers.hpp>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace dazzle {

struct ThreadPool::Impl {
  struct Job {
    void (*run)(void *data);
    void *data;
  };

  std::mutex mutex;
  std::condition_variable ready;
  std::deque<Job> jobs;
  std::vector<std::thread> threads;
  bool stopping = false;

  void work()
  {
    std::unique_lock lock(mutex);
    for (;;) {
      ready.wait(lock, [this] {
        return stopping || !jobs.empty();
      });
      if (jobs.empty()) {
        return;
      }
      auto job = jobs.front();
      jobs.pop_front();
      lock.unlock();
      job.run(job.data);
      lock.lock();
    }
  }
};

ThreadPool::ThreadPool(u32 threads) : impl_(std::make_unique<Impl>())
{
  if (!threads) {
    threads = std::max(2u, std::thread::hardware_concurrency()) - 1;
  }
  for (u32 i = 0; i < threads; ++i) {
    impl_->threads.emplace_back([impl = impl_.get()] {
      impl->work();
    });
  }
}

ThreadPool::~ThreadPool()
{
  {
    std::scoped_lock lock(impl_->mutex);
    impl_->stopping = true;
  }
  impl_->ready.notify_all();
  for (auto &thread : impl_->threads) {
    thread.join();
  }
}

Workers ThreadPool::workers() const noexcept
{
  auto post = [](void *context, void (*job)(void *), void *data) {
    auto *impl = static_cast<Impl *>(context);
    {
      std::scoped_lock lock(impl->mutex);
      impl->jobs.push_back({job, data});
    }
    impl->ready.notify_one();
  };
  return {post, impl_.get(), static_cast<u32>(impl_->threads.size())};
}

namespace detail {

namespace {

// Shared with jobs that may only start after the loop has returned, so the last one to let go frees it.
struct Loop {
  void (*body)(void *data, u32 index);
  void *data;
  u32 count;
  std::atomic<u32> next = 0;
  std::atomic<u32> done = 0;
  std::atomic<u32> owners = 1;

  void run()
  {
    for (u32 index = next++; index < count; index = next++) {
      body(data, index);
      if (++done == count) {
        done.notify_all();
      }
    }
  }

  void release()
  {
    if (--owners == 0) {
      delete this;
    }
  }
};

} // namespace

void parallel_for(const Workers &workers, u32 count, void (*body)(void *data, u32 index), void *data)
{
  u32 helpers = workers ? std::min(workers.count, count ? count - 1 : 0) : 0;
  if (!helpers) {
    for (u32 i = 0; i < count; ++i) {
      body(data, i);
    }
    return;
  }
  auto *loop = new Loop{body, data, count};
  loop->owners += helpers;
  auto help = [](void *shared) {
    auto *work = static_cast<Loop *>(shared);
    work->run();
    work->release();
  };
  for (u32 i = 0; i < helpers; ++i) {
    workers.post(workers.context, help, loop);
  }
  loop->run();
  for (u32 done = loop->done; done != count; done = loop->done) {
    loop->done.wait(done);
  }
  loop->release();
}

} // namespace detail

} // namespace dazzle
