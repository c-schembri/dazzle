#include "support.hpp"
#include <algorithm>

using namespace dazzle;
using namespace dazzle::test;

TEST_CASE("sparse textures have memory only where it was asked for")
{
  TestDevice device;
  TextureDesc desc{.width = 1024, .height = 1024, .mips = 0, .sparse = true, .name = "Sparse"};
  auto texture = device->create_texture(desc);
  if (!device->capabilities().sparse_textures) {
    CHECK(texture.error() == Errc::unsupported_feature);
    return;
  }
  REQUIRE(texture);
  if (!texture) {
    return;
  }
  auto layout = device->sparse_layout(*texture);
  CHECK(layout.tile_width == 128);
  CHECK(layout.tile_height == 128);
  CHECK(layout.tiled_mips >= 3);
  auto pipeline = device.compute("ReadLevelsCS");
  auto output = device->create_buffer({.size = 32, .stride = 4, .storage = true});
  REQUIRE(output);
  auto read = [&] {
    Readback readback;
    device.frame([&](Frame &frame) {
      {
        auto pass = frame.compute({.name = "Read", .uses = {{*output, Access::storage}}});
        pass.bind(pipeline);
        pass.constants(Constants{device->sampled(*texture), device->storage(*output)});
        pass.dispatch(8);
      }
      readback = frame.read_back(*output);
    });
    return device.read<u32>(readback);
  };
  TileRegion tiles[] = {{.x = 1}, {.x = 3, .width = 2}};
  CHECK(device->map_tiles(*texture, tiles));
  CHECK(device->map_tiles(*texture, tiles));
  std::vector<u32> texels(128 * 128);
  for (u32 tile : {1u, 3u, 4u}) {
    std::ranges::fill(texels, rgba(tile * 10, 0, 0));
    TextureRegion region{.x = tile * 128, .width = 128, .height = 128};
    CHECK(device->upload(*texture, std::as_bytes(std::span(texels)), region));
  }
  CHECK(read() == std::vector<u32>{0, 1010, 0, 1030, 1040, 0, 0, 0});
  device->unmap_tiles(*texture, std::span(tiles, 1));
  CHECK(read() == std::vector<u32>{0, 0, 0, 1030, 1040, 0, 0, 0});
  // Mapped again at once, while the old memory may not be free yet.
  CHECK(device->map_tiles(*texture, std::span(tiles, 1)));
  std::ranges::fill(texels, rgba(77, 0, 0));
  CHECK(device->upload(*texture, std::as_bytes(std::span(texels)), {.x = 128, .width = 128, .height = 128}));
  CHECK(read() == std::vector<u32>{0, 1077, 0, 1030, 1040, 0, 0, 0});
  device->destroy(*texture);
}

TEST_CASE("sampler feedback tells which levels were wanted")
{
  TestDevice device;
  auto image = device->create_texture({.width = 512, .height = 512, .mips = 0, .storage = true, .name = "Image"});
  REQUIRE(image);
  if (!image) {
    return;
  }
  auto feedback = device->create_feedback(*image, 128);
  if (!device->capabilities().sampler_feedback) {
    CHECK(feedback.error() == Errc::unsupported_feature);
    return;
  }
  REQUIRE(feedback);
  auto levels = device->create_texture({.format = Format::r8_uint, .width = 4, .height = 4});
  auto target = device.target(64, 64);
  auto pipeline = device.graphics("FullVS", "FeedbackPS");
  REQUIRE(levels);
  if (!feedback || !levels) {
    return;
  }
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.compute({.name = "Clear", .uses = {{*image, Access::storage}, {*feedback, Access::storage}}});
      pass.clear(*image, std::array<f32, 4>{0.5f, 0.5f, 0.5f, 1});
      pass.clear_feedback(*feedback);
    }
    {
      auto pass = frame.render({
        .name = "Sample",
        .colors = {{.texture = target}},
        .uses = {{*image, Access::sampled}, {*feedback, Access::storage}},
      });
      pass.bind(pipeline);
      // 64 pixels show the upper left quarter of 512 texels, so one pixel is 4 texels wide.
      struct {
        u32 image;
        u32 target = 0;
        u32 feedback;
        f32 scale;
      } constants{.image = device->sampled(*image), .feedback = device->storage(*feedback), .scale = 0.5f / 64};
      pass.constants(constants);
      pass.draw(3);
    }
    {
      auto pass = frame.copy(
        {.name = "Decode", .uses = {{*feedback, Access::resolve_source}, {*levels, Access::resolve_destination}}});
      pass.read_feedback(*feedback, *levels);
    }
    readback = frame.read_back(*levels);
  });
  auto wanted = device.read<u8>(readback);
  REQUIRE(wanted.size() == 16);
  CHECK(wanted[0] == 2);
  CHECK(wanted[5] == 2);
  CHECK(wanted[15] == 255);
}

TEST_CASE("evicted objects come back with their content")
{
  TestDevice device;
  std::vector<u32> values(1000, 42);
  auto buffer = device->create_buffer({.size = 4000, .stride = 4, .evictable = true});
  REQUIRE(buffer);
  CHECK(device->upload(*buffer, std::as_bytes(std::span(values))));
  device.frame([](Frame &) {
  });
  device->evict(*buffer);
  device.frame([](Frame &) {
  });
  CHECK(device->make_resident(*buffer));
  Readback readback;
  device.frame([&](Frame &frame) {
    readback = frame.read_back(*buffer);
  });
  CHECK(device.read<u32>(readback) == values);
}

TEST_CASE("textures leave memory when there is no room, and come back when they are used")
{
  TestDevice device;
  constexpr u32 side = 256;
  std::vector<Texture> textures;
  for (u32 i = 0; i < 4; ++i) {
    auto texture = device->create_texture({.width = side, .height = side, .evictable = true});
    REQUIRE(texture);
    textures.push_back(texture.value_or(Texture{}));
    std::vector<u32> pixels(side * side, i + 1);
    CHECK(device->upload(textures.back(), std::as_bytes(std::span(pixels))));
  }
  auto size = device->memory(textures[0]);
  CHECK(size >= side * side * 4);
  Residency residency(*device, size * 5 / 2);
  for (auto texture : textures) {
    residency.add(texture);
  }
  // Only two fit. Whichever a frame reads holds what it always did.
  auto read = [&](std::vector<u32> wanted, u32 leaving) {
    std::vector<Readback> readbacks;
    device.frame([&](Frame &frame) {
      for (auto i : wanted) {
        CHECK(residency.use(textures[i]));
        readbacks.push_back(frame.read_back(textures[i]));
      }
      CHECK(residency.update() == leaving);
    });
    for (std::size_t i = 0; i < wanted.size(); ++i) {
      auto pixels = device.read<u32>(readbacks[i]);
      CHECK(pixels.front() == wanted[i] + 1);
      CHECK(pixels.back() == wanted[i] + 1);
    }
  };
  // More are in use than fit, and nothing can go.
  read({0, 1, 2, 3}, 0);
  read({3}, 2);
  CHECK_FALSE(residency.resident(textures[0]));
  CHECK_FALSE(residency.resident(textures[1]));
  CHECK(residency.resident(textures[2]));
  read({0}, 1);
  CHECK_FALSE(residency.resident(textures[2]));
  CHECK(residency.resident(textures[3]));
  read({1, 2}, 2);
  read({1, 2}, 0);
  CHECK(residency.remove(textures[3]));
  CHECK_FALSE(residency.resident(textures[3]));
  Readback readback;
  device.frame([&](Frame &frame) {
    readback = frame.read_back(textures[3]);
  });
  CHECK(device.read<u32>(readback).front() == 4);
}

TEST_CASE("work graphs start their own work")
{
  TestDevice device;
  auto graph = device->create_work_graph({TestDevice::shader("GraphRT"), "Graph"});
  if (!device->capabilities().work_graphs) {
    CHECK(graph.error() == Errc::unsupported_feature);
    return;
  }
  REQUIRE(graph);
  auto output = device->create_buffer({.size = 64, .stride = 4, .storage = true});
  REQUIRE(output);
  if (!graph || !output) {
    return;
  }

  struct Order {
    u32 first;
    u32 count;
  };

  Order orders[] = {{0, 10}, {10, 6}};
  for (u32 round = 0; round < 2; ++round) {
    Readback readback;
    device.frame([&](Frame &frame) {
      {
        auto pass = frame.compute({.name = "Graph", .uses = {{*output, Access::storage}}});
        CHECK(pass.bind(*graph));
        pass.constants(device->storage(*output));
        pass.dispatch_graph(std::span<const Order>(orders));
      }
      readback = frame.read_back(*output);
    });
    auto values = device.read<u32>(readback);
    REQUIRE(values.size() == 16);
    for (u32 i = 0; i < values.size(); ++i) {
      CHECK(values[i] == i * 2 + 1);
    }
  }
  device->destroy(*graph);
}
