#include "support.hpp"

using namespace dazzle;
using namespace dazzle::test;

namespace {

constexpr u32 side = 16;

std::vector<u32> expected(bool moved)
{
  // Instance 4 covers the left half in front, and instance 9 everything behind it. Moving swaps the halves.
  std::vector<u32> out(side * side);
  for (u32 i = 0; i < out.size(); ++i) {
    bool left = i % side < side / 2;
    out[i] = left != moved ? 5 : 10;
  }
  return out;
}

} // namespace

TEST_CASE("rays find the nearest instance, inline and through a pipeline")
{
  TestDevice device;
  if (!device->capabilities().inline_ray_tracing) {
    CHECK(device->create_ray_scene(1).error() == Errc::unsupported_feature);
    return;
  }
  std::array<f32, 3> corners[] = {{-1, -1, 0}, {1, -1, 0}, {-1, 1, 0}, {1, 1, 0}};
  u16 order[] = {0, 1, 2, 2, 1, 3};
  auto vertices = device->create_buffer({.size = sizeof(corners), .stride = 12, .storage = true});
  auto indices = device->create_buffer(std::span<const u16>(order), "Indices", false);
  auto target = device->create_buffer({.size = side * side * 4, .stride = 4, .storage = true});
  REQUIRE(vertices);
  REQUIRE(indices);
  REQUIRE(target);
  CHECK(device->upload(*vertices, std::as_bytes(std::span(corners))));
  auto mesh = device->create_ray_mesh({
    .geometries = {{.vertices = *vertices, .vertex_count = 4, .indices = *indices, .index_count = 6, .index_size = 2}},
    .updatable = true,
    .name = "Square",
  });
  auto scene = device->create_ray_scene(2, "Scene");
  auto inline_rays = device.compute("InlineRaysCS");
  auto traced = device->create_ray_pipeline({
    .library = TestDevice::shader("TraceRT"),
    .generation = {"Generate"},
    .misses = {"Miss"},
    .hit_groups = {{.closest = "Hit"}, {.closest = "OtherHit"}},
    .payload_size = 4,
    .name = "Trace",
  });
  REQUIRE(mesh);
  REQUIRE(scene);
  REQUIRE(traced);
  if (!mesh || !scene || !traced) {
    return;
  }
  for (bool moved : {false, true}) {
    for (bool async : {false, true}) {
      RayInstance instances[] = {
        {.mesh = *mesh, .transform = {0.5f, 0, 0, moved ? 0.5f : -0.5f, 0, 1, 0, 0, 0, 0, 1, 0}, .id = 4},
        {.mesh = *mesh, .transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3}, .id = 9, .hit_group = 1, .two_sided = true},
      };
      Readback first;
      Readback second;
      device.frame([&](Frame &frame) {
        if (moved || async) {
          frame.update(std::span(&*mesh, 1), async);
        } else {
          frame.build(std::span(&*mesh, 1), async);
        }
        frame.build(*scene, instances, async);
        std::vector<Use> uses{{device->buffer(*scene), Access::rays}, {*target, Access::storage}};
        u32 constants[] = {device->sampled(*scene), device->storage(*target)};
        {
          auto pass = frame.compute({.name = "Inline", .uses = uses, .async = async});
          pass.bind(inline_rays);
          pass.constants(constants);
          pass.dispatch(side, side);
        }
        first = frame.read_back(*target);
        {
          auto pass = frame.compute({.name = "Trace", .uses = uses, .async = async});
          pass.bind(*traced);
          pass.constants(constants);
          pass.trace(side, side);
        }
        second = frame.read_back(*target);
      });
      CHECK(device.read<u32>(first) == expected(moved));
      CHECK(device.read<u32>(second) == expected(moved));
    }
  }
  device->destroy(*mesh);
  device->destroy(*scene);
  device->destroy(*traced);
}
