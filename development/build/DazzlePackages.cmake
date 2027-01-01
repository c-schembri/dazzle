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

if("imgui" IN_LIST DAZZLE_ENABLED_MODULES AND NOT DAZZLE_IMGUI_TARGET)
  FetchContent_Declare(dazzle_imgui_source
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG 1ddd7ee13d12cf2663ca175141e38398fab39711
    SOURCE_SUBDIR none)
  FetchContent_MakeAvailable(dazzle_imgui_source)
  set(DAZZLE_imgui_DIR "${dazzle_imgui_source_SOURCE_DIR}" CACHE INTERNAL "")
endif()

if("streaming" IN_LIST DAZZLE_ENABLED_MODULES)
  # Reads files straight into video memory.
  dazzle_package(storage microsoft.direct3d.directstorage 1.4.0
    0838e7f71b14acfbd1ac7ecc5e943f6c95e4f4e679e8a67f8ff6e7c102414321)
  set(DAZZLE_storage_DIR "${DAZZLE_storage_DIR}/../../native" CACHE INTERNAL "")
endif()

# Single files of a repository that holds much more: pairs of a path and a hash after the address and the folder.
function(dazzle_files url folder)
  set(files ${ARGN})
  while(files)
    list(POP_FRONT files file hash)
    file(DOWNLOAD "https://raw.githubusercontent.com/${url}/${file}" "${folder}/${file}"
      EXPECTED_HASH SHA256=${hash} TLS_VERIFY ON)
  endwhile()
endfunction()

if("window" IN_LIST DAZZLE_ENABLED_MODULES)
  # Which button is which on controllers that do not say so themselves.
  set(DAZZLE_controllers_DIR "${PROJECT_BINARY_DIR}/_deps/controllers" CACHE INTERNAL "")
  dazzle_files(mdqinc/SDL_GameControllerDB/ad9777100860e892d4970b7061e0efddd08f9f8a "${DAZZLE_controllers_DIR}"
    gamecontrollerdb.txt c1f20cc2d80da42dcd056aaa95b4f1f1faa40eee7bb1bc8584b9633919b913b8
    LICENSE 97f35b302b361680ec1e891e95d2d52097bb95abff361434916d99dc1305f127)
endif()

if("compress" IN_LIST DAZZLE_ENABLED_MODULES)
  # The encoder for HDR pictures, which is one file of a much larger library.
  set(DAZZLE_directxtex_DIR "${PROJECT_BINARY_DIR}/_deps/directxtex" CACHE INTERNAL "")
  dazzle_files(microsoft/DirectXTex/297b7979cc797f846720f7064fa36e15b77c87aa "${DAZZLE_directxtex_DIR}"
    LICENSE c2cfccb812fe482101a8f04597dfc5a9991a6b2748266c47ac91b6a5aae15383
    DirectXTex/BC.h d92ab836ddc9cd49ff59ad7f3b4d1d2145eb00a2f1c2f7af4cf1823081267f72
    DirectXTex/BC6HBC7.cpp 94af50712e84b001421d22cb793129441c7ec7cad68c602917fa55cd1315828e
    DirectXTex/DirectXTex.h 99c8b23e14d55778109748decb756441c559a2899b8aad48934a749d30980026
    DirectXTex/DirectXTex.inl bdffe79fcb857db1ad286cf59e1f6fab41008518357d6809ef0aa95bcf06688a
    DirectXTex/DirectXTexP.h 2a6f15ed8767dc92bdef5b56c2cc35b3fd1d123d73e69fa982a507eefa58aa59
    DirectXTex/scoped.h 7537cecaf8a3c7e591cc1c0c8aecfd964f20d9f551218abee9db42f86df9c1a3)
  # Only the few files of the encoder that are needed, because the repository is full of pictures.
  set(DAZZLE_bc7enc_DIR "${PROJECT_BINARY_DIR}/_deps/bc7enc" CACHE INTERNAL "")
  dazzle_files(richgel999/bc7enc_rdo/2ec7ff3da56b174336d581a75cace56ebb3d68ff "${DAZZLE_bc7enc_DIR}"
    bc7enc.cpp b90444a091530a13c61fa6375583fcc9bc9ca47e474fd71f818876de68c1b581
    bc7enc.h f40f4a956ed6a8845b7909e83831de09512424408b32ca29551bf49aee2fecf6
    rgbcx.cpp 059243ce8e8e3ec634bc1e3da3996115aaf36196a8d75a24d3dbb3c8bfe0ca98
    rgbcx.h 111bd4c0211eca172bec9d757e2e597a47c4e4731bb122c9e8761dca85711bba
    rgbcx_table4.h 5051cf4ce17cb1f9d011ef788b7c8d174f2270532da0514c9f394830bab72f36
    rgbcx_table4_small.h d484802656fb7f2249674263bbb14399ab9ccb2a997ac0030e51b17a4bf8595f
    LICENSE b3e843763e8d3bdeb0f469ecd4107fc32b5fa27ebee1af10d2066bc339292800)
endif()

if("latency" IN_LIST DAZZLE_ENABLED_MODULES)
  set(DAZZLE_antilag_DIR "${PROJECT_BINARY_DIR}/_deps/antilag" CACHE INTERNAL "")
  dazzle_files(GPUOpen-LibrariesAndSDKs/AntiLag2-SDK/390aa4a8c8655d0ae6e90079db2c85e103a96da3 "${DAZZLE_antilag_DIR}"
    LICENSE.txt 020463d3b92d6d901c9b9d93a432359529be76883bb48f76eaeeecaea2f15c71
    ffx_antilag2_dx12.h 0554c804cfb02442974b90cf1887031bfd18d41fba2054a2cd23c8ee65e6265f)
  set(DAZZLE_nvapi_DIR "${PROJECT_BINARY_DIR}/_deps/nvapi" CACHE INTERNAL "")
  dazzle_files(NVIDIA/nvapi/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e "${DAZZLE_nvapi_DIR}"
    License.txt 84726b60c17fe0f71f92a6c074c3d4087370886eba5d21ccc4ec55db37d6c8ba
    nvapi.h 9f301d0b362a017143d833ccb64d55b2d9cbd6a5c9705c11032c1d74335a6858
    nvapi_interface.h 57dc6d5651b5811b5e76e3ad07b37b40dc1a16b50da571f262f20ae3f31326bb
    nvapi_lite_common.h 06ad8425f599025043fd8acb9ac35ab41b4f25dd314edd5ededed14f93884dde
    nvapi_lite_d3dext.h 2322db28a2f7384ff6df6fd1110b48e99660fa29956a2cbcd28a9d7157017e1a
    nvapi_lite_salend.h 92017f8e26f585601f4eaac475fa9e542eaa2f99a80e376dde52f2f73ab18e67
    nvapi_lite_salstart.h 9db770e52947b33d68b0c1f17bc21edd9d736b824ccecee2c5c527d48a89be93
    nvapi_lite_sli.h 2a9c75faecb32bc7a5237a4b83cc28a6a488c75493e44bf28688abf3fec01a34
    nvapi_lite_stereo.h bd6fe69136cff36c73a9967a7cef37186791d9b7c3eb3ae7ac61b4efa628325b
    nvapi_lite_surround.h 197ad1e4762b2243904b0a13418747436ae70e4824099bf56be4804c4c29956f)
endif()

if("fsr" IN_LIST DAZZLE_ENABLED_MODULES)
  # Version 2.4.0. The libraries are signed by AMD, which its drivers insist on. Together they have 87 MB.
  set(DAZZLE_fsr_DIR "${PROJECT_BINARY_DIR}/_deps/fsr" CACHE INTERNAL "")
  dazzle_files(
    GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX "${DAZZLE_fsr_DIR}"
    api/include/ffx_api.h 4d9dcf243ef5efbf03340a02f16b51a22053243a22e8a9a0b3ce91c26982b4bf
    api/include/ffx_api_types.h 53f07c113a9ba493f297656e4481b6539aed0afc9f3cc8da682aa477d270c46c
    api/include/dx12/ffx_api_dx12.h c9afbc3c4c673723e9e5369a666f0ff54560543b5a93537f8ff453bf1c3bf530
    upscalers/include/ffx_upscale.h 13091e7fe5fd9c82b1fb7c044b9f08f664d9653f599d2ea500738709236fca4d
    framegeneration/include/ffx_framegeneration.h bc78a18aa95f5157b4699b0602700592b624788c5bc55d1762cb46a1b6557ca1
    framegeneration/include/ffx_framegeneration_api_types.h 396596af3df63310674e8036abd2ad0fcd061e61334e7a2c76653a2be3c686b4
    framegeneration/include/dx12/ffx_api_framegeneration_dx12.h 8ddb1cb78f83caf3598509df4968e84c851504cd6c00d9923261a5fc2c7ef0ed
    signedbin/amd_fidelityfx_loader_dx12.dll e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb
    signedbin/amd_fidelityfx_upscaler_dx12.dll aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace
    signedbin/amd_fidelityfx_framegeneration_dx12.dll e6843252f58b0341a0d80f6a20bc0d840643ee95bc48c22cac08745344577bb6
    docs/license.md 32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb)
endif()
