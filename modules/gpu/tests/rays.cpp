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

TEST_CASE("rays find shapes of their own inside boxes")
{
  TestDevice device;
  if (!device->capabilities().inline_ray_tracing) {
    return;
  }
  RayBox boxes[] = {{{-0.9f, -0.4f, -0.1f}, {-0.1f, 0.4f, 0.1f}}, {{-0.35f, -0.6f, 2.9f}, {0.85f, 0.6f, 3.1f}}};
  auto buffer = device->create_buffer(std::span<const RayBox>(boxes), "Boxes", false);
  auto target = device->create_buffer({.size = side * side * 4, .stride = 4, .storage = true});
  REQUIRE(buffer);
  REQUIRE(target);
  RayMeshDesc desc{.geometries = {{.boxes = *buffer, .box_count = 2}}, .name = "Circles"};
  auto mesh = device->create_ray_mesh(desc);
  auto scene = device->create_ray_scene(1);
  auto inline_rays = device.compute("InlineBoxesCS");
  auto traced = device->create_ray_pipeline({
    .library = TestDevice::shader("TraceRT"),
    .generation = {"Generate"},
    .misses = {"Miss"},
    .hit_groups = {{.closest = "BoxHit", .intersection = "FindCircle"}},
    .payload_size = 4,
    .name = "Boxes",
  });
  REQUIRE(mesh);
  REQUIRE(scene);
  REQUIRE(traced);
  if (!mesh || !scene || !traced) {
    return;
  }
  std::vector<u32> circles(side * side);
  for (u32 i = 0; i < circles.size(); ++i) {
    auto x = (static_cast<f32>(i % side) + 0.5f) / side * 2 - 1;
    auto y = (static_cast<f32>(i / side) + 0.5f) / side * 2 - 1;
    circles[i] = std::hypot(x + 0.5f, y) < 0.4f ? 1 : std::hypot(x - 0.25f, y) < 0.6f ? 2 : 0;
  }
  Readback first;
  Readback second;
  device.frame([&](Frame &frame) {
    frame.build(std::span(&*mesh, 1));
    RayInstance instance{.mesh = *mesh};
    frame.build(*scene, std::span(&instance, 1));
    std::vector<Use> uses{{device->buffer(*scene), Access::rays}, {*target, Access::storage}};
    u32 constants[] = {device->sampled(*scene), device->storage(*target)};
    {
      auto pass = frame.compute({.name = "Inline", .uses = uses});
      pass.bind(inline_rays);
      pass.constants(constants);
      pass.dispatch(side, side);
    }
    first = frame.read_back(*target);
    {
      auto pass = frame.compute({.name = "Trace", .uses = uses});
      pass.bind(*traced);
      pass.constants(constants);
      pass.trace(side, side);
    }
    second = frame.read_back(*target);
  });
  CHECK(device.read<u32>(first) == circles);
  CHECK(device.read<u32>(second) == circles);

  desc.geometries.push_back({.vertices = *buffer, .vertex_count = 3});
  CHECK(device->create_ray_mesh(desc).error() == Errc::invalid_argument);
  desc.geometries = {{.boxes = *buffer, .box_count = 2, .box_stride = 28}};
  CHECK(device->create_ray_mesh(desc).error() == Errc::invalid_argument);
}

TEST_CASE("compacted ray meshes take less memory and look the same")
{
  TestDevice device;
  if (!device->capabilities().inline_ray_tracing) {
    return;
  }
  // Two squares of many small triangles. One covers the left half of the other.
  constexpr u32 cells = 40;
  std::vector<std::array<f32, 3>> corners;
  for (u32 y = 0; y < cells; ++y) {
    for (u32 x = 0; x < cells; ++x) {
      for (auto [i, j] : {std::pair{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}}) {
        auto place = [](u32 cell, int step) {
          return static_cast<f32>(cell + step) / cells * 2 - 1;
        };
        corners.push_back({place(x, i), place(y, j), 0});
      }
    }
  }
  auto vertices = device->create_buffer(std::span<const std::array<f32, 3>>(corners), "Corners");
  auto target = device->create_buffer({.size = side * side * 4, .stride = 4, .storage = true});
  REQUIRE(vertices);
  REQUIRE(target);
  std::vector<RayMesh> meshes;
  for (u32 i = 0; i < 3; ++i) {
    auto mesh = device->create_ray_mesh({
      .geometries = {{.vertices = *vertices, .vertex_count = static_cast<u32>(corners.size())}},
      .updatable = i == 1,
      // The last one stays as it is.
      .compactable = i < 2,
    });
    REQUIRE(mesh);
    meshes.push_back(mesh.value_or(RayMesh{}));
  }
  auto scene = device->create_ray_scene(2);
  auto inline_rays = device.compute("InlineRaysCS");
  REQUIRE(scene);
  if (!scene) {
    return;
  }
  auto sizes = [&] {
    std::vector<u64> out;
    for (auto mesh : meshes) {
      out.push_back(device->memory(mesh));
    }
    return out;
  };
  auto draw = [&](Frame &frame) {
    RayInstance instances[] = {
      {.mesh = meshes[0], .transform = {0.5f, 0, 0, -0.5f, 0, 1, 0, 0, 0, 0, 1, 0}, .id = 4, .two_sided = true},
      {.mesh = meshes[1], .transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3}, .id = 9, .two_sided = true},
    };
    frame.build(*scene, instances);
    {
      auto pass = frame.compute(
        {.name = "Inline", .uses = {{device->buffer(*scene), Access::rays}, {*target, Access::storage}}});
      pass.bind(inline_rays);
      pass.constants(std::array<u32, 2>{device->sampled(*scene), device->storage(*target)});
      pass.dispatch(side, side);
    }
    return frame.read_back(*target);
  };
  auto before = sizes();
  bool software = device_options().software;
  // Twice, because building again needs the full size again.
  for (u32 round = 0; round < 2; ++round) {
    Readback built;
    Readback compacted;
    Readback updated;
    device.frame([&](Frame &frame) {
      frame.build(meshes);
      // Nobody knows the sizes yet.
      CHECK(frame.compact(meshes) == 0);
      built = draw(frame);
    });
    CHECK(sizes() == before);
    device.frame([&](Frame &frame) {
      // The software device has no gaps to close.
      CHECK(frame.compact(meshes) == (software ? 0 : 2));
      CHECK(frame.compact(meshes) == 0);
      compacted = draw(frame);
    });
    auto after = sizes();
    CHECK((software || after[0] < before[0]));
    CHECK((software || after[1] < before[1]));
    CHECK(after[2] == before[2]);
    device.frame([&](Frame &frame) {
      frame.update(std::span(meshes).subspan(1, 1));
      updated = draw(frame);
    });
    CHECK(device.read<u32>(built) == expected(false));
    CHECK(device.read<u32>(compacted) == expected(false));
    CHECK(device.read<u32>(updated) == expected(false));
  }
}
