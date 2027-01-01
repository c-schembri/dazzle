# Microsoft ships these as NuGet packages, which are zip files. Every download is pinned by its hash.
include(FetchContent)

function(dazzle_package name id version hash)
  FetchContent_Declare(dazzle_${name}
    URL "https://api.nuget.org/v3-flatcontainer/${id}/${version}/${id}.${version}.nupkg"
    URL_HASH SHA256=${hash}
    DOWNLOAD_NAME ${name}.zip
    SOURCE_SUBDIR none)
  FetchContent_MakeAvailable(dazzle_${name})
  set(DAZZLE_${name}_DIR "${dazzle_${name}_SOURCE_DIR}/build/native" CACHE INTERNAL "")
endfunction()

# The Direct3D 12 runtime that programs carry with them, so features do not depend on the Windows version.
set(DAZZLE_AGILITY_VERSION 621 CACHE INTERNAL "")
dazzle_package(agility microsoft.direct3d.d3d12 1.621.0
  560fb6b1904812529fb505a71840674ec1f34bbe48fba47729170370cdaf0141)
# The shader compiler.
dazzle_package(dxc microsoft.direct3d.dxc 1.9.2609.5
  73cfa082245918c2cc1ec6740250eb7377e83a757b3b3a3e16e0d71535bfbfc3)
if(DAZZLE_BUILD_TESTS)
  # Software rendering. The copy inside Windows is too old for Shader Model 6.6.
  dazzle_package(warp microsoft.direct3d.warp 1.0.23
    700769c2beeea43561f0a0e4337532fbd712be37db8a005ab72f17823f34f3f5)
endif()

# Suballocation of video memory, compiled into dazzle::gpu.
FetchContent_Declare(dazzle_memory
  GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator.git
  GIT_TAG effc7adce42a12b4fec956826baaff19d7e26b19
  SOURCE_SUBDIR none)
FetchContent_MakeAvailable(dazzle_memory)
set(DAZZLE_memory_DIR "${dazzle_memory_SOURCE_DIR}" CACHE INTERNAL "")

if("imgui" IN_LIST DAZZLE_MODULES)
  FetchContent_Declare(dazzle_imgui_source
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG 1ddd7ee13d12cf2663ca175141e38398fab39711
    SOURCE_SUBDIR none)
  FetchContent_MakeAvailable(dazzle_imgui_source)
  set(DAZZLE_imgui_DIR "${dazzle_imgui_source_SOURCE_DIR}" CACHE INTERNAL "")
endif()
