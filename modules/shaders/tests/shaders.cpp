#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dazzle/shaders.hpp>
#include <filesystem>
#include <fstream>
#include <process.h>

using namespace dazzle;

namespace {

// A folder that goes away with the test.
class Folder {
public:
  Folder() : path_(std::filesystem::temp_directory_path() / ("dazzle-shaders-" + std::to_string(_getpid())))
  {
    std::filesystem::create_directories(path_);
  }

  ~Folder()
  {
    std::filesystem::remove_all(path_);
  }

  std::string write(const char *name, std::string_view text) const
  {
    auto path = path_ / name;
    std::ofstream(path, std::ios::binary) << text;
    return path.string();
  }

private:
  std::filesystem::path path_;
};

constexpr std::string_view shared_source = "struct Constants { float4 color; uint target; uint count; };\n";
constexpr std::string_view main_source = R"(
#include "shared.hlsli"
#include <dazzle/bindings.hlsli>
ConstantBuffer<Constants> constants : register(b0);
[numthreads(GROUP, 4, 1)]
void FillCS(uint3 id : SV_DispatchThreadID)
{
  RWTexture2D<float4> target = ResourceDescriptorHeap[constants.target];
  target[id.xy] = constants.color * constants.count;
}
)";

} // namespace

TEST_CASE("compiling reports files, layout and mistakes, and notices changes")
{
  Folder folder;
  auto shared = folder.write("shared.hlsli", shared_source);
  ShaderSource source{
    .file = folder.write("main.hlsl", main_source),
    .entry = "FillCS",
    .defines = {"GROUP=8"},
    .includes = {DAZZLE_TEST_INCLUDES},
  };
  auto compiled = compile_shader(source);
  REQUIRE(compiled);
  if (!compiled) {
    return;
  }
  CHECK(compiled->files.size() == 3);

  auto info = inspect_shader(compiled->shader);
  REQUIRE(info);
  if (!info) {
    return;
  }
  CHECK(info->group == std::array<u32, 3>{8, 4, 1});
  REQUIRE(info->constants.size() == 1);
  auto &constants = info->constants[0];
  CHECK(constants.name == "constants");
  CHECK(constants.reg == 0);
  CHECK(constants.size == 24);
  REQUIRE(constants.members.size() == 3);
  CHECK(constants.members[1].name == "target");
  CHECK(constants.members[1].offset == 16);
  CHECK(constants.members[1].size == 4);

  ShaderWatcher watcher;
  watcher.add(compiled->files);
  CHECK_FALSE(watcher.changed());
  folder.write("shared.hlsli", "nonsense");
  // Files written within one tick of the clock would look the same.
  std::filesystem::last_write_time(shared, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2));
  CHECK(watcher.changed());
  CHECK_FALSE(watcher.changed());
  auto broken = compile_shader(source);
  REQUIRE_FALSE(broken);
  CHECK(broken.error() == Errc::invalid_shader);
  CHECK(compile_shader({.file = "missing.hlsl", .entry = "FillCS"}).error() == Errc::not_found);
  CHECK(compile_shader({.file = source.file, .entry = "Fill"}).error() == Errc::invalid_argument);
  std::vector<u8> nonsense(50);
  CHECK_FALSE(inspect_shader(Shader(std::span<const u8>(nonsense))));
}
