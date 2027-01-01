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

if("streaming" IN_LIST DAZZLE_MODULES)
  # Reads files straight into video memory.
  dazzle_package(storage microsoft.direct3d.directstorage 1.4.0
    0838e7f71b14acfbd1ac7ecc5e943f6c95e4f4e679e8a67f8ff6e7c102414321)
  set(DAZZLE_storage_DIR "${DAZZLE_storage_DIR}/../../native" CACHE INTERNAL "")
endif()

if("compress" IN_LIST DAZZLE_MODULES)
  # Only the few files of the encoder that are needed, because the repository is full of pictures.
  set(DAZZLE_bc7enc_DIR "${PROJECT_BINARY_DIR}/_deps/bc7enc" CACHE INTERNAL "")
  set(bc7enc_files
    bc7enc.cpp b90444a091530a13c61fa6375583fcc9bc9ca47e474fd71f818876de68c1b581
    bc7enc.h f40f4a956ed6a8845b7909e83831de09512424408b32ca29551bf49aee2fecf6
    rgbcx.cpp 059243ce8e8e3ec634bc1e3da3996115aaf36196a8d75a24d3dbb3c8bfe0ca98
    rgbcx.h 111bd4c0211eca172bec9d757e2e597a47c4e4731bb122c9e8761dca85711bba
    rgbcx_table4.h 5051cf4ce17cb1f9d011ef788b7c8d174f2270532da0514c9f394830bab72f36
    rgbcx_table4_small.h d484802656fb7f2249674263bbb14399ab9ccb2a997ac0030e51b17a4bf8595f
    LICENSE b3e843763e8d3bdeb0f469ecd4107fc32b5fa27ebee1af10d2066bc339292800)
  while(bc7enc_files)
    list(POP_FRONT bc7enc_files file hash)
    file(DOWNLOAD
      "https://raw.githubusercontent.com/richgel999/bc7enc_rdo/2ec7ff3da56b174336d581a75cace56ebb3d68ff/${file}"
      "${DAZZLE_bc7enc_DIR}/${file}" EXPECTED_HASH SHA256=${hash} TLS_VERIFY ON)
  endwhile()
endif()
