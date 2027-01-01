#include <dazzle>
#include <imgui.h>
#include <cstdio>
#include <stdexcept>

namespace {

template <class T>
T take(dazzle::Result<T> result)
{
  if (!result) {
    throw std::runtime_error(result.error().message());
  }
  return std::move(*result);
}

void run()
{
  auto window = take(dazzle::Window::create({.title = "Consumer", .visible = false}));
  auto device = take(dazzle::Device::create({.software = true}));
  auto renderer = take(dazzle::Renderer::create(device));
  auto surface = take(renderer.create_surface_shader({.code = take(dazzle::SurfaceCode::load("Land"))}));
  if (renderer.status(surface) == dazzle::PipelineStatus::failed) {
    throw std::runtime_error("The surface shader did not work");
  }
  take(renderer.create_sky_shader({.code = take(dazzle::SkyCode::load("Plain"))}));
  auto layer = take(dazzle::ImGuiLayer::create(device, window, dazzle::Format::rgba8_srgb));
  auto target = take(
    device.create_texture({.format = dazzle::Format::rgba8_srgb, .width = 64, .height = 64, .target = true}));
  auto shader = take(dazzle::Shader::load("DoubleCS"));
  auto pipeline = take(device.create_pipeline(dazzle::ComputePipelineDesc{shader, "Double"}));
  auto output = take(device.create_buffer({.size = 4, .stride = 4, .storage = true}));
  if (take(dazzle::inspect_shader(shader)).group[0] != 1) {
    throw std::runtime_error("The shader was described wrongly");
  }

  auto storage = take(dazzle::Storage::create(device));
  auto packed = take(dazzle::squeeze(std::vector<std::byte>(1000)));
  if (take(dazzle::unsqueeze(packed, 1000)).size() != 1000) {
    throw std::runtime_error("The data was unpacked wrongly");
  }

  auto upscaler = take(dazzle::FsrUpscaler::create(device));
  if (dazzle::LatencyReducer(device).method() != dazzle::LatencyMethod::none) {
    throw std::runtime_error("WARP cannot reduce latency");
  }

  auto frame = take(device.begin_frame());
  {
    auto pass = frame.compute({.name = "Double", .uses = {{output, dazzle::Access::storage}}});
    pass.bind(pipeline);
    pass.constants(device.storage(output));
    pass.dispatch(1);
  }
  auto readback = frame.read_back(output);
  if (!renderer.draw(frame, {}, target)) {
    throw std::runtime_error("The scene was not drawn");
  }
  layer.begin_frame();
  ImGui::Text("Hello");
  layer.draw(frame, target);
  if (!device.submit(std::move(frame)) || !device.wait_idle()) {
    throw std::runtime_error("The frame failed");
  }
  auto bytes = device.read(readback);
  if (!bytes || bytes->front() != std::byte{42}) {
    throw std::runtime_error("The shader wrote something else");
  }
}

} // namespace

int main()
{
  try {
    run();
  } catch (const std::exception &error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
  return 0;
}
