#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dazzle/core/detail/pool.hpp>
#include <dazzle/list.hpp>
#include <dazzle/result.hpp>
#include <dazzle/workers.hpp>
#include <algorithm>
#include <array>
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

TEST_CASE("a list keeps its values when it outgrows itself, is copied and is moved")
{
  List<int, 4> list{1, 2, 3};
  list.push_back(4);
  // From the list itself, while it grows.
  list.push_back(list[0]);
  CHECK(std::ranges::equal(list, std::array{1, 2, 3, 4, 1}));
  auto copy = list;
  copy.emplace_back(9);
  CHECK(list.size() == 5);
  auto moved = std::move(copy);
  CHECK(moved.back() == 9);
  CHECK(copy.empty());
  copy = {7, 8};
  moved = std::move(copy);
  CHECK(std::ranges::equal(moved, std::array{7, 8}));
  std::vector<int> others{5, 6};
  moved = others;
  moved.insert(moved.end(), list.begin(), list.end());
  CHECK(std::ranges::equal(moved, std::array{5, 6, 1, 2, 3, 4, 1}));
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
