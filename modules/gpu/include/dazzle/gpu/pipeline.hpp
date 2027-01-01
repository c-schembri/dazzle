#pragma once

#include <dazzle/gpu/resource.hpp>
#include <dazzle/result.hpp>
#include <string_view>

namespace dazzle {

/// Compiled shader code. Copies share the same bytes.
class Shader {
public:
  Shader() = default;
  /// Copies the bytes.
  explicit Shader(std::span<const std::byte> code);

  /// Embedded shaders are arrays of unsigned char.
  explicit Shader(std::span<const u8> code) : Shader(std::as_bytes(code))
  {
  }

  /// Read shaders/<name>.cso beside the program, where dazzle_add_shaders() puts it, or a full path.
  static Result<Shader> load(std::string_view name);

  std::span<const std::byte> code() const noexcept;

  explicit operator bool() const noexcept
  {
    return !code().empty();
  }

private:
  std::shared_ptr<const std::vector<std::byte>> code_;
};

enum class Topology : u8 {
  triangles,
  triangle_strip,
  lines,
  line_strip,
  points,
};

enum class Cull : u8 {
  none,
  front,
  back,
};

enum class Blend : u8 {
  none,
  /// Colour times alpha over what is there.
  alpha,
  /// Colour already multiplied by alpha, over what is there.
  premultiplied,
  add,
  multiply,
};

enum class StencilOperation : u8 {
  keep,
  zero,
  replace,
  increment_clamp,
  decrement_clamp,
  invert,
  increment_wrap,
  decrement_wrap,
};

struct StencilFace {
  Compare compare = Compare::always;
  StencilOperation fail = StencilOperation::keep;
  StencilOperation depth_fail = StencilOperation::keep;
  StencilOperation pass = StencilOperation::keep;
};

/// One value of a vertex that the input assembler reads. Reading vertices from a buffer in the shader needs none.
struct VertexInput {
  /// HLSL semantic, such as POSITION.
  std::string semantic;
  u32 semantic_index = 0;
  Format format = Format::rgb32_float;
  /// Which buffer of RenderPass::vertices() holds it, and where within one vertex.
  u32 slot = 0;
  u32 offset = 0;
  bool per_instance = false;
};

struct ColorOutput {
  Format format = Format::rgba16_float;
  Blend blend = Blend::none;
  /// Channels to write, one bit each for red, green, blue and alpha.
  u8 write_mask = 15;
  /// While blending, lower the alpha that is there by how much is drawn over it, instead of raising it.
  bool lowers_alpha = false;
};

/// Everything fixed about a draw. Use vertex, or mesh with an optional amplification shader.
struct GraphicsPipelineDesc {
  Shader vertex;
  Shader amplification;
  Shader mesh;
  Shader pixel;
  std::vector<VertexInput> inputs;
  std::vector<ColorOutput> colors;
  Format depth = Format::none;
  Compare depth_compare = Compare::greater_equal;
  bool depth_write = true;
  bool depth_clip = true;
  i32 depth_bias = 0;
  f32 depth_bias_slope = 0;
  bool stencil = false;
  u8 stencil_read_mask = 255;
  u8 stencil_write_mask = 255;
  StencilFace stencil_front;
  StencilFace stencil_back;
  Topology topology = Topology::triangles;
  Cull cull = Cull::back;
  bool front_counter_clockwise = true;
  bool wireframe = false;
  /// Cover also what a triangle only touches.
  bool conservative = false;
  bool alpha_to_coverage = false;
  u32 samples = 1;
  std::string name;
};

struct ComputePipelineDesc {
  Shader compute;
  std::string name;
};

enum class PipelineStatus : u8 {
  /// Still being compiled by the workers.
  compiling,
  ready,
  failed,
};

} // namespace dazzle
