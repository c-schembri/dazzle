#pragma once

#include <dazzle/gpu/pipeline.hpp>
#include <dazzle/result.hpp>
#include <array>
#include <string>
#include <vector>

namespace dazzle {

/// What to compile.
struct ShaderSource {
  /// Path of the HLSL file.
  std::string file;
  /// Its end gives the stage, as for dazzle_add_shaders(): VS, PS, CS, MS, AS or RT.
  std::string entry;
  /// Such as "SHADOWS" or "LIGHTS=4".
  std::vector<std::string> defines;
  /// Folders for #include, besides the one of the file. Add Dazzle's own shaders/include for bindings.hlsli.
  std::vector<std::string> includes;
  /// Keep what a debugger needs, and leave out the optimizations that confuse it.
  bool debug = false;
};

struct CompiledShader {
  Shader shader;
  /// Warnings of the compiler.
  std::string messages;
  /// Every file that went into it, for ShaderWatcher.
  std::vector<std::string> files;
};

/// Compile HLSL for Shader Model 6.6 while the program runs. Mistakes go to the log with their line. Needs
/// dxcompiler.dll beside the program, where dazzle_deploy(<target> COMPILER) puts it. Blocks for a moment. Thread-safe.
Result<CompiledShader> compile_shader(const ShaderSource &source);

/// One value that a vertex shader reads from the input assembler, or that a pixel shader writes.
struct ShaderParameter {
  std::string semantic;
  u32 index = 0;
  /// Channels from 1 to 4.
  u32 channels = 0;
};

struct ShaderConstant {
  std::string name;
  u32 offset = 0;
  u32 size = 0;
};

/// One block of constants.
struct ShaderConstants {
  std::string name;
  u32 reg = 0;
  u32 space = 0;
  u32 size = 0;
  std::vector<ShaderConstant> members;
};

struct ShaderInfo {
  /// Threads of a compute, mesh or amplification group.
  std::array<u32, 3> group{};
  std::vector<ShaderParameter> inputs;
  std::vector<ShaderParameter> outputs;
  std::vector<ShaderConstants> constants;
  u32 instructions = 0;
};

/// Look up what a shader expects, for example to check that a C++ struct still matches. Thread-safe.
Result<ShaderInfo> inspect_shader(const Shader &shader);

/// Notices when shader files change on disk. Use it on one thread at a time.
class ShaderWatcher {
public:
  /// Start watching files, or look at them anew if they are watched already.
  void add(const std::vector<std::string> &files);
  /// Whether any file changed since it was added or since the last call. Looks at the disk, so a few times a second is
  /// enough. Files that are being written count once they can be read again.
  bool changed();

private:
  struct File {
    std::string path;
    i64 time = 0;
  };

  std::vector<File> files_;
};

} // namespace dazzle
