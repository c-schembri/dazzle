#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "support.hpp"
#include <dazzle/window.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <filesystem>
#include <numeric>
#include <thread>

using namespace dazzle;
using namespace dazzle::test;

namespace {

std::vector<u32> numbers(u32 count)
{
  std::vector<u32> out(count);
  std::iota(out.begin(), out.end(), 0u);
  return out;
}

using Color = std::array<f32, 4>;

} // namespace

TEST_CASE("a compute pass reads uploads and its results come back")
{
  TestDevice device;
  auto pipeline = device.compute("MultiplyCS");
  auto input = numbers(1000);
  auto source = device->create_buffer(std::span<const u32>(input), "Input");
  auto target = device->create_buffer({.size = 4000, .stride = 4, .storage = true, .name = "Output"});
  REQUIRE(source);
  REQUIRE(target);
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.compute({.name = "Multiply", .uses = {{*target, Access::storage}}});
      CHECK(pass.bind(pipeline));
      pass.constants(Constants{device->sampled(*source), device->storage(*target), 3, 7});
      pass.dispatch(1000);
    }
    readback = frame.read_back(*target);
  });
  auto output = device.read<u32>(readback);
  REQUIRE(output.size() == 1000);
  for (u32 i = 0; i < 1000; ++i) {
    CHECK(output[i] == i * 3 + 7);
  }
  CHECK_FALSE(device->read(readback));
  auto timings = device->timings();
  REQUIRE(timings.size() == 2);
  CHECK(timings[0].name == "Multiply");
  CHECK(timings[0].gpu_ms >= 0);
  CHECK(timings[1].start_ms >= timings[0].start_ms);
}

TEST_CASE("textures keep their rows, regions, layers and levels")
{
  TestDevice device;
  auto texture = device->create_texture({.width = 5, .height = 3, .layers = 2, .mips = 2, .name = "Small"});
  REQUIRE(texture);
  // Seven texels for each row of five, as for a part of a larger image.
  auto texels = numbers(21);
  CHECK(device->upload(*texture, std::as_bytes(std::span(texels)), {.layer = 1}, 28));
  std::vector<u32> patch{100, 101, 102, 103};
  CHECK(
    device->upload(*texture, std::as_bytes(std::span(patch)), {.layer = 1, .x = 3, .y = 1, .width = 2, .height = 2}));
  std::vector<u32> level{7, 8};
  CHECK(device->upload(*texture, std::as_bytes(std::span(level)), {.mip = 1}));
  CHECK_FALSE(device->upload(*texture, std::as_bytes(std::span(level))));
  CHECK_FALSE(device->upload(*texture, std::as_bytes(std::span(level)), {.mip = 2}));
  Readback first;
  Readback second;
  device.frame([&](Frame &frame) {
    first = frame.read_back(*texture, 0, 1);
    second = frame.read_back(*texture, 1, 0);
  });
  CHECK(device.read<u32>(first) == std::vector<u32>{0, 1, 2, 3, 4, 7, 8, 9, 100, 101, 14, 15, 16, 102, 103});
  CHECK(device.read<u32>(second) == level);
}

TEST_CASE("invalid descriptions are refused")
{
  TestDevice device;
  CHECK(device->create_texture({.width = 0}).error() == Errc::invalid_argument);
  CHECK(device->create_texture({.width = 4, .height = 4, .mips = 4}).error() == Errc::invalid_argument);
  CHECK(device->create_texture({.kind = TextureKind::cube, .layers = 5}).error() == Errc::invalid_argument);
  CHECK(
    device->create_texture({.format = Format::bc7_unorm, .width = 4, .height = 4, .storage = true}).error() ==
    Errc::invalid_argument);
  CHECK(device->create_buffer({.size = 0}).error() == Errc::invalid_argument);
  CHECK(Shader::load("missing").error() == Errc::not_found);
}

TEST_CASE("drawing clears, blends, tests depth and resolves samples")
{
  TestDevice device;
  constexpr u32 size = 16;
  auto samples = device.target(size, size, {.samples = 4, .name = "Samples"});
  auto depth = device.target(size, size, {.format = Format::d32_float, .samples = 4, .name = "Depth"});
  auto output = device.target(size, size, {.name = "Output"});
  GraphicsPipelineDesc desc{.depth = Format::d32_float, .samples = 4};
  auto opaque = device.graphics("FullVS", "UniformPS", desc);
  desc.colors = {{Format::rgba8_unorm, Blend::alpha}};
  desc.topology = Topology::triangle_strip;
  auto blended = device.graphics("HalfVS", "UniformPS", desc);
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.render({
        .name = "Draw",
        .colors = {{.texture = samples, .clear = {0, 0, 1, 1}, .resolve = output}},
        .depth = {.texture = depth},
      });
      CHECK(pass.bind(opaque));
      pass.constants(Constants{.extra = std::bit_cast<u32>(0.25f)});
      pass.uniforms(1, Color{0, 1, 0, 1});
      pass.draw(3);
      // Further away with reversed depth, so nothing of it may show.
      pass.constants(Constants{.extra = std::bit_cast<u32>(0.125f)});
      pass.uniforms(1, Color{1, 1, 1, 1});
      pass.draw(3);
      CHECK(pass.bind(blended));
      pass.uniforms(1, Color{1, 0, 0, 0.5f});
      pass.draw(4);
    }
    readback = frame.read_back(output);
  });
  auto pixels = device.read<u32>(readback);
  REQUIRE(pixels.size() == size * size);
  CHECK(pixels[size - 1] == rgba(0, 255, 0));
  auto left = pixels[0];
  CHECK(std::abs(static_cast<i32>(left & 255) - 128) <= 1);
  CHECK(std::abs(static_cast<i32>(left >> 8 & 255) - 128) <= 1);
}

TEST_CASE("vertex and index buffers reach the input assembler")
{
  TestDevice device;
  auto target = device.target(4, 4);
  GraphicsPipelineDesc desc;
  desc.inputs = {
    {.semantic = "POSITION", .format = Format::rg32_float},
    {.semantic = "COLOR", .format = Format::rgba8_unorm, .offset = 8},
  };
  auto pipeline = device.graphics("VertexVS", "VertexPS", desc);

  struct Vertex {
    f32 x;
    f32 y;
    u32 color;
  };

  auto color = rgba(10, 20, 30);
  Vertex corners[] = {{9, 9, 0}, {-1, -1, color}, {3, -1, color}, {-1, 3, color}};
  u16 order[] = {1, 2, 3};
  auto vertices = device->create_buffer(std::span<const Vertex>(corners), "Vertices", false);
  REQUIRE(vertices);
  Readback readback;
  device.frame([&](Frame &frame) {
    auto indices = frame.allocate(sizeof(order));
    std::memcpy(indices.bytes.data(), order, sizeof(order));
    {
      auto pass = frame.render(
        {.name = "Draw", .colors = {{.texture = target}}, .uses = {{*vertices, Access::vertices}}});
      pass.bind(pipeline);
      pass.vertices(0, *vertices, sizeof(Vertex));
      pass.indices(indices, 2);
      pass.draw_indexed(3);
    }
    readback = frame.read_back(target);
  });
  CHECK(device.read<u32>(readback) == std::vector<u32>(16, color));
}

TEST_CASE("passes recorded by many threads run in the order they were made")
{
  TestDevice device;
  ThreadPool threads(6);
  constexpr u32 count = 40;
  auto target = device.target(8, 8);
  auto pipeline = device.graphics("FullVS", "ValuePS");
  for (u32 round = 0; round < 5; ++round) {
    Readback readback;
    device.frame([&](Frame &frame) {
      auto pieces = frame.render_parallel({.name = "Pieces", .colors = {{.texture = target}}}, count);
      REQUIRE(pieces.size() == count);
      parallel_for(threads.workers(), count, [&](u32 i) {
        // Last first, so that the order of recording is not the one that counts.
        auto index = count - 1 - i;
        auto pass = std::move(pieces[index]);
        pass.bind(pipeline);
        for (u32 j = 0; j < 20; ++j) {
          pass.uniforms(1, Color{});
          pass.constants(Constants{.value = index + 1 + round});
          pass.draw(3);
        }
      });
      readback = frame.read_back(target);
    });
    CHECK(device.read<u32>(readback) == std::vector<u32>(64, rgba(count + round, 0, 0)));
  }
}

TEST_CASE("async compute takes turns with graphics on the same things")
{
  TestDevice device;
  auto pipeline = device.compute("AddColorCS");
  auto draw = device.graphics("FullVS", "SamplePS");
  auto image = device.target(8, 8, {.storage = true, .name = "Image"});
  auto other = device.target(8, 8, {.storage = true, .name = "Other"});
  constexpr u32 frames = 20;
  Readback last;
  for (u32 i = 0; i < frames; ++i) {
    auto frame = device->begin_frame();
    REQUIRE(frame);
    if (!frame) {
      return;
    }
    // Draw, add on the other queue, draw the result back and add once more.
    auto add = [&](Texture from, Texture to) {
      auto pass = frame->compute(
        {.name = "Add", .uses = {{from, Access::sampled}, {to, Access::storage}}, .async = true});
      pass.bind(pipeline);
      pass.constants(Constants{device->sampled(from), device->storage(to)});
      pass.uniforms(1, Color{4 / 255.0f, 0, 0, 0});
      pass.dispatch(1);
    };
    {
      auto clear = frame->render({.name = "Clear", .colors = {{.texture = image, .clear = {i / 255.0f, 0, 0, 1}}}});
    }
    add(image, other);
    {
      auto pass = frame->render(
        {.name = "Copy", .colors = {{.texture = image, .load = Load::discard}}, .uses = {{other, Access::sampled}}});
      pass.bind(draw);
      pass.constants(Constants{device->sampled(other)});
      pass.draw(3);
    }
    add(image, other);
    last = frame->read_back(other);
    CHECK(device->submit(std::move(*frame)));
  }
  CHECK(device->wait_idle());
  CHECK(device.read<u32>(last) == std::vector<u32>(64, rgba(frames - 1 + 8, 0, 0)));
  auto timings = device->timings();
  CHECK(std::ranges::count_if(timings, [](const PassTiming &timing) {
    return timing.async;
  }) == 2);
}

TEST_CASE("buffers pass between queues")
{
  TestDevice device;
  auto pipeline = device.compute("MultiplyCS");
  auto first = device->create_buffer({.size = 256, .stride = 4, .storage = true});
  auto second = device->create_buffer({.size = 256, .stride = 4, .storage = true});
  REQUIRE(first);
  REQUIRE(second);
  auto input = numbers(64);
  CHECK(device->upload(*first, std::as_bytes(std::span(input))));
  Readback readback;
  device.frame([&](Frame &frame) {
    for (u32 i = 0; i < 9; ++i) {
      auto from = i % 2 ? *second : *first;
      auto to = i % 2 ? *first : *second;
      auto pass = frame.compute(
        {.name = "Step", .uses = {{from, Access::sampled}, {to, Access::storage}}, .async = i % 3 == 1});
      pass.bind(pipeline);
      pass.constants(Constants{device->sampled(from), device->storage(to), 2, 1});
      pass.dispatch(64);
    }
    readback = frame.read_back(*second);
  });
  auto output = device.read<u32>(readback);
  REQUIRE(output.size() == 64);
  for (u32 i = 0; i < 64; ++i) {
    CHECK(output[i] == (i + 1) * 512 - 1);
  }
}

TEST_CASE("mip levels average light, in every kind of texture")
{
  TestDevice device;
  auto checks = [&](TextureDesc desc, u32 expected) {
    desc.mips = 0;
    desc.storage = true;
    auto texture = device->create_texture(desc);
    REQUIRE(texture);
    if (!texture) {
      return;
    }
    std::vector<u32> texels(static_cast<std::size_t>(desc.width) * desc.height * desc.depth);
    for (std::size_t i = 0; i < texels.size(); ++i) {
      auto x = i % desc.width;
      texels[i] = x % 2 ? rgba(255, 255, 255) : rgba(0, 0, 0);
    }
    for (u32 layer = 0; layer < desc.layers; ++layer) {
      CHECK(device->upload(*texture, std::as_bytes(std::span(texels)), {.layer = layer}));
    }
    std::vector<Readback> levels;
    auto mips = device->description(*texture).mips;
    CHECK(mips > 1);
    device.frame([&](Frame &frame) {
      frame.generate_mips(*texture);
      for (u32 mip = 1; mip < mips; ++mip) {
        levels.push_back(frame.read_back(*texture, mip, desc.layers - 1));
      }
    });
    for (auto level : levels) {
      for (auto texel : device.read<u32>(level)) {
        CHECK(std::abs(static_cast<i32>(texel & 255) - static_cast<i32>(expected)) <= 1);
        CHECK((texel >> 24) == 255);
      }
    }
  };
  checks({.width = 16, .height = 8}, 128);
  // Half the light is a brighter number once it is encoded for the eye.
  checks({.format = Format::rgba8_srgb, .width = 16, .height = 16}, 188);
  checks({.kind = TextureKind::cube, .width = 8, .height = 8, .layers = 6}, 128);
  checks({.kind = TextureKind::volume, .width = 8, .height = 8, .depth = 4}, 128);
}

TEST_CASE("temporary textures share memory and still keep apart")
{
  TestDevice device;
  auto fill = device.graphics("FullVS", "ValuePS");
  auto sample = device.graphics("FullVS", "SamplePS");
  TextureDesc desc{.width = 256, .height = 256, .target = true};
  auto output = device.target(256, 256);
  u64 used = 0;
  for (u32 round = 0; round < 6; ++round) {
    Readback readback;
    device.frame([&](Frame &frame) {
      Texture previous;
      for (u32 i = 0; i < 10; ++i) {
        auto next = frame.temporary(desc);
        REQUIRE(next);
        if (!next) {
          return;
        }
        std::vector<Use> uses;
        if (previous) {
          uses.push_back({previous, Access::sampled});
        }
        {
          auto pass = frame.render(
            {.name = "Step", .colors = {{.texture = *next, .load = Load::discard}}, .uses = uses});
          pass.bind(previous ? sample : fill);
          pass.constants(Constants{previous ? device->sampled(previous) : 0, 0, 90 + round});
          pass.draw(3);
        }
        if (previous) {
          frame.release(previous);
        }
        previous = *next;
      }
      {
        auto pass = frame.render(
          {.name = "Last", .colors = {{.texture = output}}, .uses = {{previous, Access::sampled}}});
        pass.bind(sample);
        pass.constants(Constants{device->sampled(previous)});
        pass.draw(3);
      }
      readback = frame.read_back(output);
    });
    CHECK(device.read<u32>(readback) == std::vector<u32>(256 * 256, rgba(90 + round, 0, 0)));
    // Later rounds have to get by with the memory of the first ones.
    if (round == 2) {
      used = device->memory().used;
    }
  }
  CHECK(device->memory().used <= used + (1 << 20));
}

TEST_CASE("the GPU chooses what to draw")
{
  TestDevice device;
  auto target = device.target(8, 8);
  auto pipeline = device.graphics("HalfVS", "FirstPS", {.topology = Topology::triangle_strip});
  DrawArguments draws[] = {{.constant = 50, .vertices = 4}, {.constant = 60, .vertices = 4}, {.constant = 70}};
  u32 counts[] = {0, 2};
  auto arguments = device->create_buffer(std::span<const DrawArguments>(draws), "Draws");
  auto count = device->create_buffer(std::span<const u32>(counts), "Count");
  REQUIRE(arguments);
  REQUIRE(count);
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.render({
        .name = "Draw",
        .colors = {{.texture = target}},
        .uses = {{*arguments, Access::indirect}, {*count, Access::indirect}},
      });
      pass.bind(pipeline);
      pass.draw_indirect(*arguments, 0, 3, *count, 4);
    }
    readback = frame.read_back(target);
  });
  auto pixels = device.read<u32>(readback);
  REQUIRE(pixels.size() == 64);
  CHECK(pixels[0] == rgba(60, 0, 0));
  CHECK(pixels[7] == 0);
}

TEST_CASE("indirect draws bring one constant and keep the others")
{
  TestDevice device;
  auto pixel_value = device.graphics("FullVS", "SecondPS");
  auto vertex_value = device.graphics("ShiftVS", "FirstPS");
  DrawArguments draws[] = {{.constant = 70, .vertices = 3}};
  DrawIndexedArguments indexed_draws[] = {{.constant = 70, .indices = 3}};
  u32 order[] = {0, 1, 2};
  auto arguments = device->create_buffer(std::span<const DrawArguments>(draws), "Draws");
  auto indexed_arguments = device->create_buffer(std::span<const DrawIndexedArguments>(indexed_draws), "Indexed draws");
  auto indices = device->create_buffer(std::span<const u32>(order), "Indices", false);
  REQUIRE(arguments);
  REQUIRE(indexed_arguments);
  REQUIRE(indices);
  for (bool indexed : {false, true}) {
    for (bool bind_first : {false, true}) {
      CAPTURE(indexed);
      CAPTURE(bind_first);
      std::array<Readback, 4> by_pixel;
      std::array<Readback, 4> by_vertex;
      device.frame([&](Frame &frame) {
        for (u32 i = 0; i < 4; ++i) {
          for (bool vertex : {false, true}) {
            auto target = device.target(4, 1);
            {
              auto pass = frame.render({
                .name = "Draw",
                .colors = {{.texture = target}},
                .uses = {{*arguments, Access::indirect}, {*indexed_arguments, Access::indirect}},
              });
              auto pipeline = vertex ? vertex_value : pixel_value;
              if (bind_first) {
                pass.bind(pipeline);
              }
              pass.constants(std::array<u32, 2>{9, vertex ? i : i + 1});
              if (!bind_first) {
                pass.bind(pipeline);
              }
              if (indexed) {
                pass.indices(*indices);
                pass.draw_indexed_indirect(*indexed_arguments, 0, 1);
              } else {
                pass.draw_indirect(*arguments, 0, 1);
              }
            }
            (vertex ? by_vertex : by_pixel)[i] = frame.read_back(target);
            device->destroy(target);
          }
        }
      });
      for (u32 i = 0; i < 4; ++i) {
        CAPTURE(i);
        CHECK(device.read<u32>(by_pixel[i]) == std::vector<u32>(4, rgba(i + 1, 0, 0)));
        std::vector<u32> shifted(4, 0);
        shifted[i] = rgba(70, 0, 0);
        CHECK(device.read<u32>(by_vertex[i]) == shifted);
      }
    }
  }
}

TEST_CASE("batched draws find their instance through an input")
{
  TestDevice device;
  auto pipeline = device->create_pipeline(
    GraphicsPipelineDesc{
      .vertex = TestDevice::shader("ColumnVS"),
      .pixel = TestDevice::shader("VertexPS"),
      .inputs = {{.semantic = "INSTANCE", .format = Format::r32_uint, .per_instance = true}},
      .colors = {{Format::rgba8_unorm}},
      .cull = Cull::none,
    });
  BatchedArguments draws[] = {
    {.indices = 3, .first_instance = 1},
    {.indices = 3, .first_index = 3, .first_instance = 4},
    {.indices = 3, .instances = 2, .first_instance = 6},
    {.indices = 3, .first_instance = 0},
  };
  // The second draw starts later.
  u32 order[] = {0, 1, 2, 2, 0, 1};
  u32 numbers[] = {0, 1, 2, 3, 4, 5, 6, 7};
  u32 counts[] = {9, 3};
  auto arguments = device->create_buffer(std::span<const BatchedArguments>(draws), "Draws");
  auto indices = device->create_buffer(std::span<const u32>(order), "Indices", false);
  auto instances = device->create_buffer(std::span<const u32>(numbers), "Numbers", false);
  auto count = device->create_buffer(std::span<const u32>(counts), "Counts");
  REQUIRE(pipeline);
  REQUIRE(arguments);
  REQUIRE(indices);
  REQUIRE(instances);
  REQUIRE(count);
  if (!pipeline) {
    return;
  }
  auto target = device.target(8, 1);
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.render({
        .name = "Columns",
        .colors = {{.texture = target}},
        .uses = {{*arguments, Access::indirect}, {*count, Access::indirect}},
      });
      pass.bind(*pipeline);
      pass.constants(std::array<u32, 3>{0, 0, 200});
      pass.indices(*indices);
      pass.vertices(0, *instances, sizeof(u32));
      pass.draw_indexed_batched(*arguments, 0, 4, *count, sizeof(u32));
    }
    readback = frame.read_back(target);
  });
  std::vector<u32> expected(8, 0);
  for (u32 i : {1u, 4u, 6u, 7u}) {
    expected[i] = rgba(i * 10, 200, 0);
  }
  CHECK(device.read<u32>(readback) == expected);
}

TEST_CASE("mesh shaders draw without vertices")
{
  TestDevice device;
  GraphicsPipelineDesc desc{.cull = Cull::none};
  desc.mesh = TestDevice::shader("FullMS");
  desc.pixel = TestDevice::shader("VertexPS");
  desc.colors = {{Format::rgba8_unorm}};
  auto pipeline = device->create_pipeline(desc);
  if (!device->capabilities().mesh_shaders) {
    CHECK(pipeline.error() == Errc::unsupported_feature);
    return;
  }
  REQUIRE(pipeline);
  auto target = device.target(4, 4);
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.render({.name = "Mesh", .colors = {{.texture = target}}});
      pass.bind(*pipeline);
      pass.draw_mesh(1);
    }
    readback = frame.read_back(target);
  });
  CHECK(device.read<u32>(readback) == std::vector<u32>(16, rgba(0, 255, 0)));
}

TEST_CASE("indirect mesh draws bring one constant to every stage")
{
  TestDevice device;
  if (!device->capabilities().mesh_shaders) {
    return;
  }
  auto constant = [](u32 value, u32 place, u32 count) {
    return value << 16 | place << 8 | count;
  };
  for (bool amplified : {false, true}) {
    GraphicsPipelineDesc desc{.cull = Cull::none};
    if (amplified) {
      desc.amplification = TestDevice::shader("CellsAS");
    }
    desc.mesh = TestDevice::shader(amplified ? "CellsMS" : "AloneMS");
    desc.pixel = TestDevice::shader("VertexPS");
    desc.colors = {{Format::rgba8_unorm}};
    auto pipeline = device->create_pipeline(desc);
    REQUIRE(pipeline);
    if (!pipeline) {
      return;
    }
    // Without the other stage, the draw itself says how many there are.
    auto groups = [&](u32 count) {
      return amplified ? 1 : count;
    };
    MeshArguments draws[] = {
      {.constant = constant(50, 1, 2), .x = groups(2)},
      {.constant = constant(90, 5, 1), .x = groups(1)},
      {.constant = constant(130, 8, 0), .x = groups(0)},
      {.constant = constant(170, 11, 3), .x = groups(3)},
      {.constant = constant(210, 15, 1), .x = groups(1)},
    };
    u32 counts[] = {4};
    auto arguments = device->create_buffer(std::span<const MeshArguments>(draws), "Draws");
    auto count = device->create_buffer(std::span<const u32>(counts), "Count");
    REQUIRE(arguments);
    REQUIRE(count);
    for (bool indirect : {false, true}) {
      CAPTURE(amplified);
      CAPTURE(indirect);
      auto target = device.target(16, 1);
      Readback readback;
      device.frame([&](Frame &frame) {
        {
          auto pass = frame.render({
            .name = "Cells",
            .colors = {{.texture = target}},
            .uses = {{*arguments, Access::indirect}, {*count, Access::indirect}},
          });
          pass.bind(*pipeline);
          if (indirect) {
            pass.draw_mesh_indirect(*arguments, 0, 5, *count);
          } else {
            for (auto i : {0, 1, 3}) {
              pass.draw_constant(draws[i].constant);
              pass.draw_mesh(draws[i].x);
            }
          }
        }
        readback = frame.read_back(target);
      });
      std::vector<u32> expected(16);
      for (auto place : {1, 2}) {
        expected[place] = rgba(50, 50, 0);
      }
      expected[5] = rgba(90, 90, 0);
      for (auto place : {11, 12, 13}) {
        expected[place] = rgba(170, 170, 0);
      }
      auto found = device.read<u32>(readback);
      CHECK(found == expected);
      device->destroy(target);
    }
  }
}

TEST_CASE("full meshlets fill a picture, with and without colours")
{
  TestDevice device;
  if (!device->capabilities().mesh_shaders) {
    return;
  }
  GraphicsPipelineDesc desc{.cull = Cull::none};
  desc.amplification = TestDevice::shader("StripsAS");
  desc.mesh = TestDevice::shader("StripsMS");
  desc.pixel = TestDevice::shader("VertexPS");
  desc.colors = {{Format::rgba8_unorm}};
  auto colored = device->create_pipeline(desc);
  desc.pixel = {};
  desc.colors = {};
  desc.depth = Format::d32_float;
  auto depth_only = device->create_pipeline(desc);
  REQUIRE(colored);
  REQUIRE(depth_only);
  if (!colored || !depth_only) {
    return;
  }
  MeshArguments draws[] = {{.x = 2}};
  auto arguments = device->create_buffer(std::span<const MeshArguments>(draws), "Draws");
  auto depth = device->create_texture({.format = Format::d32_float, .width = 64, .height = 64});
  REQUIRE(arguments);
  REQUIRE(depth);
  for (bool indirect : {false, true}) {
    CAPTURE(indirect);
    auto target = device.target(64, 64);
    Readback colors;
    Readback depths;
    device.frame([&](Frame &frame) {
      auto draw = [&](RenderPass &pass) {
        if (indirect) {
          pass.draw_mesh_indirect(*arguments, 0, 1);
        } else {
          pass.draw_mesh(2);
        }
      };
      {
        auto pass = frame.render(
          {.name = "Depth", .depth = {.texture = *depth}, .uses = {{*arguments, Access::indirect}}});
        pass.bind(*depth_only);
        draw(pass);
      }
      {
        auto pass = frame.render(
          {.name = "Colours", .colors = {{.texture = target}}, .uses = {{*arguments, Access::indirect}}});
        pass.bind(*colored);
        draw(pass);
      }
      colors = frame.read_back(target);
      depths = frame.read_back(*depth);
    });
    CHECK(device.read<u32>(colors) == std::vector<u32>(64 * 64, rgba(0, 255, 0)));
    CHECK(device.read<f32>(depths) == std::vector<f32>(64 * 64, 0.5f));
    device->destroy(target);
  }
}

TEST_CASE("depth can be tested and sampled in the same pass")
{
  TestDevice device;
  auto depth = device.target(4, 4, {.format = Format::d32_float_s8_uint});
  auto output = device.target(4, 4);
  GraphicsPipelineDesc desc{.depth = Format::d32_float_s8_uint, .depth_write = false};
  auto pipeline = device.graphics("FullVS", "SamplePS", desc);
  Readback readback;
  device.frame([&](Frame &frame) {
    {
      auto pass = frame.render({.name = "Depth", .depth = {.texture = depth, .clear = 0.5f}});
    }
    {
      auto pass = frame.render({
        .name = "Read",
        .colors = {{.texture = output}},
        .depth = {.texture = depth, .load = Load::load, .read_only = true},
        .uses = {{depth, Access::sampled}},
      });
      pass.bind(pipeline);
      pass.constants(Constants{device->sampled(depth), 0, 0, std::bit_cast<u32>(0.75f)});
      pass.draw(3);
    }
    readback = frame.read_back(output);
  });
  auto pixels = device.read<u32>(readback);
  REQUIRE(pixels.size() == 16);
  CHECK(std::abs(static_cast<i32>(pixels[5] & 255) - 128) <= 1);
  CHECK(device->sampled_stencil(depth) != device->sampled(depth));
}

TEST_CASE("loading threads fill textures while frames use them")
{
  TestDevice device;
  auto pipeline = device.compute("GatherCS");
  constexpr u32 count = 200;
  std::vector<Texture> textures(count);
  std::atomic<u32> made = 0;
  std::thread loader([&] {
    for (u32 i = 0; i < count; ++i) {
      std::vector<u32> texels(64 * 64, rgba(i, 0, 0));
      auto texture = device->create_texture({.width = 64, .height = 64});
      if (!texture || !device->upload(*texture, std::as_bytes(std::span(texels)))) {
        break;
      }
      textures[i] = *texture;
      ++made;
    }
  });
  auto output = device->create_buffer({.size = count * 4, .stride = 4, .storage = true});
  REQUIRE(output);
  u32 drawn = 0;
  while (drawn < count) {
    auto ready = made.load();
    Readback readback;
    device.frame([&](Frame &frame) {
      if (!ready) {
        return;
      }
      std::vector<u32> indices(count, device->sampled(textures[0]));
      for (u32 i = 0; i < ready; ++i) {
        indices[i] = device->sampled(textures[i]);
      }
      {
        // Textures that no pass writes need no mention.
        auto pass = frame.compute({.name = "Gather", .uses = {{*output, Access::storage}}});
        pass.bind(pipeline);
        pass.constants(Constants{frame.structured(std::span<const u32>(indices)), device->storage(*output)});
        pass.dispatch(count);
      }
      readback = frame.read_back(*output);
    });
    if (!ready) {
      continue;
    }
    auto values = device.read<u32>(readback);
    for (u32 i = 0; i < ready; ++i) {
      CHECK(values[i] == i);
    }
    drawn = ready;
  }
  loader.join();
  CHECK(device->uploads_finished());
}

TEST_CASE("destroyed objects stay until the GPU has finished with them")
{
  TestDevice device;
  auto pipeline = device.compute("MultiplyCS");
  auto input = numbers(64);
  auto warm = device->memory().used;
  for (u32 i = 0; i < 100; ++i) {
    auto source = device->create_buffer(std::span<const u32>(input), "Short");
    auto target = device->create_buffer({.size = 1 << 20, .stride = 4, .storage = true});
    auto frame = device->begin_frame();
    REQUIRE(source);
    REQUIRE(target);
    REQUIRE(frame);
    if (!source || !target || !frame) {
      return;
    }
    {
      auto pass = frame->compute({.name = "Use", .uses = {{*target, Access::storage}}});
      pass.bind(pipeline);
      pass.constants(Constants{device->sampled(*source), device->storage(*target), 1, 0});
      pass.dispatch(64);
    }
    device->destroy(*source);
    device->destroy(*target);
    device->destroy(*target);
    CHECK(device->submit(std::move(*frame)));
  }
  CHECK(device->wait_idle());
  CHECK(device->memory().used < warm + (80ull << 20));
}

TEST_CASE("pipelines compile on workers, fail politely, reload and come back from the cache")
{
  auto path = std::filesystem::temp_directory_path() / ("dazzle-test-" + std::to_string(time_ns()) + ".pipelines");
  ThreadPool threads(4);
  auto options = device_options();
  options.workers = threads.workers();
  options.pipeline_cache = path.string();
  for (u32 run = 0; run < 2; ++run) {
    TestDevice device(options);
    std::vector<Pipeline> pipelines;
    for (u32 i = 0; i < 16; ++i) {
      pipelines.push_back(device.graphics("FullVS", "UniformPS", {.depth_bias = static_cast<i32>(i)}));
    }
    for (auto pipeline : pipelines) {
      CHECK(device->wait(pipeline) == PipelineStatus::ready);
    }
    auto changing = device.compute("MultiplyCS");
    CHECK(device->reload(changing, ComputePipelineDesc{TestDevice::shader("GatherCS"), "New"}));
    CHECK(device->status(changing) == PipelineStatus::ready);
    device->destroy(pipelines[0]);
    CHECK(device->wait_idle());
    // A worker counts a pipeline until just after it is ready.
    for (u32 i = 0; i < 5000 && device->pipelines_compiling(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(device->pipelines_compiling() == 0);
  }
  CHECK(std::filesystem::file_size(path) > 0);
  std::filesystem::remove(path);
}

TEST_CASE("a pipeline that fails leaves the old one in place")
{
  auto options = device_options();
  auto device = Device::create(options);
  REQUIRE(device);
  if (!device) {
    return;
  }
  auto good = device->create_pipeline(ComputePipelineDesc{TestDevice::shader("MultiplyCS"), "Good"});
  REQUIRE(good);
  std::vector<u8> nonsense(64, 1);
  ComputePipelineDesc bad{Shader(std::span<const u8>(nonsense)), "Bad"};
  CHECK_FALSE(device->create_pipeline(bad));
  CHECK(device->reload(*good, bad).error() == Errc::invalid_shader);
  CHECK(device->status(*good) == PipelineStatus::ready);
}

TEST_CASE("a window shows frames while another thread resizes it")
{
  TestDevice device;
  auto window = Window::create({.title = "Dazzle test", .width = 320, .height = 200, .visible = false});
  REQUIRE(window);
  if (!window) {
    return;
  }
  auto pipeline = device.graphics("FullVS", "UniformPS", {.colors = {{Format::rgba8_srgb}}});
  {
    auto swapchain = Swapchain::create(*device, window->native_handle(), {.vsync = false});
    REQUIRE(swapchain);
    if (!swapchain) {
      return;
    }
    CHECK(swapchain->format() == Format::rgba8_srgb);
    std::atomic<bool> stop = false;
    std::thread resizer([&] {
      for (u32 i = 0; i < 20; ++i) {
        window->set_size(300 + i * 7, 220 + i * 3);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
      }
      stop = true;
    });
    Readback readback;
    u32 width = 0;
    u32 height = 0;
    bool last = false;
    while (!last) {
      last = stop;
      auto frame = device->begin_frame();
      REQUIRE(frame);
      if (!frame) {
        break;
      }
      auto picture = frame->acquire(*swapchain);
      REQUIRE(picture);
      if (picture && *picture) {
        width = swapchain->width();
        height = swapchain->height();
        {
          auto pass = frame->render({.name = "Window", .colors = {{.texture = *picture}}});
          pass.bind(pipeline);
          pass.uniforms(1, Color{0, 0, 1, 1});
          pass.draw(3);
        }
        readback = frame->read_back(*picture);
      }
      CHECK(device->submit(std::move(*frame)));
    }
    resizer.join();
    CHECK(device->wait_idle());
    CHECK(width == window->width());
    CHECK(height == window->height());
    CHECK(device.read<u32>(readback) == std::vector<u32>(static_cast<std::size_t>(width) * height, rgba(0, 0, 255)));
    for (auto space : {ColorSpace::linear, ColorSpace::hdr10, ColorSpace::srgb}) {
      CHECK(swapchain->set_color_space(space));
      device.frame([&](Frame &frame) {
        auto picture = frame.acquire(*swapchain);
        REQUIRE(picture);
        auto pass = frame.render({.name = "Clear", .colors = {{.texture = *picture}}});
      });
    }
    CHECK(swapchain->display().maximum_nits >= 0);
  }
}

TEST_CASE("equal samplers share one place")
{
  TestDevice device;
  auto first = device->sampler({.filter = Filter::anisotropic});
  auto second = device->sampler({.wrap = Wrap::clamp});
  CHECK(first != second);
  CHECK(device->sampler({.filter = Filter::anisotropic}) == first);
}

TEST_CASE("pictures survive a trip through a file")
{
  auto path = (std::filesystem::temp_directory_path() / ("dazzle-test-" + std::to_string(time_ns()) + ".png")).string();
  std::vector<u32> pixels{rgba(1, 2, 3), rgba(255, 0, 0), rgba(0, 255, 0), rgba(0, 0, 255), 0xff000000, rgba(9, 8, 7)};
  auto bytes = std::as_bytes(std::span(pixels));
  CHECK(save_png(path, bytes, 3, 2));
  auto image = load_image(path);
  std::filesystem::remove(path);
  REQUIRE(image);
  if (!image) {
    return;
  }
  CHECK(image->width == 3);
  CHECK(image->height == 2);
  CHECK(std::ranges::equal(image->pixels, bytes));
  CHECK_FALSE(load_image(path));
  CHECK_FALSE(load_image(bytes));
  CHECK_FALSE(save_png(path, bytes, 30, 20));
}

TEST_CASE("coarse shading covers blocks of pixels, for a whole draw or by tile")
{
  TestDevice device;
  auto &capabilities = device->capabilities();
  if (!capabilities.shading_rate) {
    return;
  }
  auto pipeline = device.graphics("FullVS", "PlacePS");
  auto tile = std::max(capabilities.shading_rate_tile, 8u);
  auto width = tile * 2;
  auto target = device.target(width, tile);
  // The right tile is coarse.
  std::array<u8, 2> rates{static_cast<u8>(ShadingRate::full), static_cast<u8>(ShadingRate::two_by_two)};
  auto image = device->create_texture({.format = Format::r8_uint, .width = 2, .height = 1});
  REQUIRE(image);
  CHECK(device->upload(*image, std::as_bytes(std::span(rates))));
  auto draw = [&](ShadingRate rate, bool by_tile) {
    Readback readback;
    device.frame([&](Frame &frame) {
      {
        std::vector<Use> uses;
        if (by_tile) {
          uses.emplace_back(*image, Access::shading_rate);
        }
        auto pass = frame.render({.name = "Rate", .colors = {{.texture = target}}, .uses = uses});
        pass.bind(pipeline);
        pass.shading_rate(rate);
        if (by_tile) {
          pass.shading_rate_image(*image);
        }
        pass.draw(3);
      }
      readback = frame.read_back(target);
    });
    return device.read<u32>(readback);
  };
  auto block = [&](const std::vector<u32> &pixels, u32 x) {
    return pixels[x] == pixels[x + 1] && pixels[x] == pixels[x + width] && pixels[x] == pixels[x + width + 1];
  };
  CHECK_FALSE(block(draw(ShadingRate::full, false), 0));
  CHECK(block(draw(ShadingRate::two_by_two, false), 0));
  if (capabilities.shading_rate_image) {
    auto pixels = draw(ShadingRate::full, true);
    CHECK_FALSE(block(pixels, 0));
    CHECK(block(pixels, tile));
  }
}
