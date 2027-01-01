#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/result.hpp>
#include <dazzle/workers.hpp>
#include <atomic>
#include <vector>

using namespace dazzle;

TEST_CASE("errors compare with their code and have a message")
{
  Result<int> result = fail(Errc::device_lost);
  REQUIRE_FALSE(result);
  CHECK(result.error() == Errc::device_lost);
  CHECK_FALSE(result.error().message().empty());
  CHECK(detail::native_error(static_cast<long>(0x887A0005)) == Errc::device_lost);
}

TEST_CASE("a handle goes stale when its object is removed")
{
  struct Tag;
  detail::Pool<int, Tag> pool;
  auto first = pool.add(7);
  REQUIRE(pool.find(first));
  CHECK(*pool.find(first) == 7);
  int old = 0;
  CHECK(pool.remove(first, old));
  CHECK(old == 7);
  CHECK_FALSE(pool.remove(first, old));
  auto second = pool.add(8);
  CHECK(second.index == first.index);
  CHECK(pool.find(first) == nullptr);
  CHECK(*pool.find(second) == 8);
  CHECK(pool.find({}) == nullptr);
  CHECK(pool.find({5000, 1}) == nullptr);
}

TEST_CASE("pool addresses stay put while it grows")
{
  struct Tag;
  detail::Pool<u32, Tag> pool;
  std::vector<Handle<Tag>> handles;
  auto *first = pool.find(pool.add(0));
  for (u32 i = 1; i < 2000; ++i) {
    handles.push_back(pool.add(i));
  }
  CHECK(*first == 0);
  for (u32 i = 0; i < handles.size(); ++i) {
    CHECK(*pool.find(handles[i]) == i + 1);
  }
}

TEST_CASE("parallel_for visits every index once, also nested and without workers")
{
  ThreadPool threads(4);
  for (auto workers : {threads.workers(), Workers{}}) {
    for (u32 count : {0u, 1u, 3u, 1000u}) {
      std::vector<std::atomic<u32>> hits(count);
      parallel_for(workers, count, [&](u32 i) {
        ++hits[i];
      });
      for (auto &hit : hits) {
        CHECK(hit == 1);
      }
    }
    std::atomic<u32> total = 0;
    parallel_for(workers, 20, [&](u32) {
      parallel_for(workers, 20, [&](u32) {
        ++total;
      });
    });
    CHECK(total == 400);
  }
}
