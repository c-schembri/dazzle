#pragma once

#include <doctest/doctest.h>
#include <dazzle/gpu.hpp>
#include <cstdlib>

namespace dazzle::test {

/// Options for the kind of device that this run is about, with every check on.
inline DeviceOptions device_options()
{
  return {.software = std::getenv("DAZZLE_TEST_SOFTWARE") != nullptr, .validation = true};
}

/// A device that fails its test if Direct3D had anything to complain about.
class TestDevice {
public:
  explicit TestDevice(const DeviceOptions &options = device_options()) : device_(Device::create(options))
  {
    REQUIRE_MESSAGE(device_, device_.error().message());
  }

  ~TestDevice()
  {
    if (device_) {
      CHECK(device_->wait_idle());
      CHECK(device_->validation_errors() == 0);
    }
  }

  explicit operator bool() const
  {
    return device_.has_value();
  }

  Device *operator->()
  {
    return &*device_;
  }

  Device &operator*()
  {
    return *device_;
  }

  /// Record a frame, submit it and wait for it.
  template <class F>
  void frame(F &&record)
  {
    auto frame = device_->begin_frame();
    REQUIRE(frame);
    if (frame) {
      record(*frame);
      CHECK(device_->submit(std::move(*frame)));
      CHECK(device_->wait_idle());
    }
  }

  template <class T>
  std::vector<T> read(Readback readback)
  {
    auto bytes = device_->read(readback);
    REQUIRE(bytes);
    if (!bytes) {
      return {};
    }
    std::vector<T> out(bytes->size() / sizeof(T));
    std::memcpy(out.data(), bytes->data(), out.size() * sizeof(T));
    return out;
  }

  Pipeline compute(const char *name)
  {
    auto pipeline = device_->create_pipeline(ComputePipelineDesc{shader(name), name});
    REQUIRE(pipeline);
    return pipeline.value_or(Pipeline{});
  }

  Pipeline graphics(const char *vertex, const char *pixel, GraphicsPipelineDesc desc = {})
  {
    desc.vertex = shader(vertex);
    desc.pixel = shader(pixel);
    desc.cull = Cull::none;
    desc.name = pixel;
    if (desc.colors.empty()) {
      desc.colors = {{Format::rgba8_unorm}};
    }
    auto pipeline = device_->create_pipeline(desc);
    REQUIRE(pipeline);
    return pipeline.value_or(Pipeline{});
  }

  Texture target(u32 width, u32 height, TextureDesc desc = {})
  {
    desc.width = width;
    desc.height = height;
    desc.target = true;
    auto texture = device_->create_texture(desc);
    REQUIRE(texture);
    return texture.value_or(Texture{});
  }

  static Shader shader(const char *name)
  {
    auto loaded = Shader::load(name);
    REQUIRE(loaded);
    return loaded.value_or(Shader{});
  }

private:
  Result<Device> device_;
};

/// The layout of Constants in test.hlsl.
struct Constants {
  u32 source = 0;
  u32 target = 0;
  u32 value = 0;
  u32 extra = 0;
};

constexpr u32 rgba(u32 r, u32 g, u32 b, u32 a = 255)
{
  return r | g << 8 | b << 16 | a << 24;
}

} // namespace dazzle::test
