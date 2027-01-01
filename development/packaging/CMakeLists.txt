include(CMakePackageConfigHelpers)

set(package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/dazzle")
configure_package_config_file(dazzle-config.cmake.in "${PROJECT_BINARY_DIR}/dazzle-config.cmake"
  INSTALL_DESTINATION "${package_dir}")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/dazzle-config-version.cmake"
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMinorVersion)
install(FILES "${PROJECT_BINARY_DIR}/dazzle-config.cmake" "${PROJECT_BINARY_DIR}/dazzle-config-version.cmake"
  "${PROJECT_SOURCE_DIR}/development/build/DazzleModule.cmake"
  "${PROJECT_SOURCE_DIR}/development/build/DazzleShaders.cmake"
  DESTINATION "${package_dir}")
install(EXPORT dazzle-targets NAMESPACE dazzle:: DESTINATION "${package_dir}")
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION share/dazzle/licenses RENAME dazzle-LICENSE)

if("gpu" IN_LIST DAZZLE_ENABLED_MODULES)
  # What dazzle_deploy() and dazzle_add_shaders() need.
  install(FILES "${DAZZLE_agility_DIR}/bin/x64/D3D12Core.dll" "${DAZZLE_agility_DIR}/bin/x64/d3d12SDKLayers.dll"
    DESTINATION share/dazzle/agility/bin/x64)
  install(FILES "${DAZZLE_dxc_DIR}/bin/x64/dxc.exe" "${DAZZLE_dxc_DIR}/bin/x64/dxcompiler.dll"
    "${DAZZLE_dxc_DIR}/bin/x64/dxil.dll" DESTINATION share/dazzle/dxc/bin/x64)
  install(DIRECTORY "${DAZZLE_SHADER_INCLUDE_DIR}/" DESTINATION share/dazzle/shaders)
  install(FILES "${DAZZLE_memory_DIR}/LICENSE.txt" DESTINATION share/dazzle/licenses
    RENAME D3D12MemoryAllocator-LICENSE)
  if(DAZZLE_warp_DIR)
    install(FILES "${DAZZLE_warp_DIR}/bin/x64/d3d10warp.dll" DESTINATION share/dazzle/warp/bin/x64 OPTIONAL)
  endif()
endif()

if("render" IN_LIST DAZZLE_ENABLED_MODULES)
  install(DIRECTORY "${DAZZLE_RENDER_SHADER_INCLUDE_DIR}/" DESTINATION share/dazzle/shaders)
endif()

if("streaming" IN_LIST DAZZLE_ENABLED_MODULES)
  install(FILES "${DAZZLE_storage_DIR}/bin/x64/dstorage.dll" "${DAZZLE_storage_DIR}/bin/x64/dstoragecore.dll"
    DESTINATION share/dazzle/storage/bin/x64)
  install(FILES "${DAZZLE_storage_DIR}/lib/x64/dstorage.lib" DESTINATION share/dazzle/storage/lib/x64)
  install(FILES "${DAZZLE_storage_DIR}/../LICENSE.txt" DESTINATION share/dazzle/licenses RENAME DirectStorage-LICENSE)
endif()

if("latency" IN_LIST DAZZLE_ENABLED_MODULES)
  install(FILES "${DAZZLE_antilag_DIR}/LICENSE.txt" DESTINATION share/dazzle/licenses RENAME AntiLag2-LICENSE)
  install(FILES "${DAZZLE_nvapi_DIR}/License.txt" DESTINATION share/dazzle/licenses RENAME NVAPI-LICENSE)
endif()

if("fsr" IN_LIST DAZZLE_ENABLED_MODULES)
  install(FILES "${DAZZLE_fsr_DIR}/signedbin/amd_fidelityfx_loader_dx12.dll"
    "${DAZZLE_fsr_DIR}/signedbin/amd_fidelityfx_upscaler_dx12.dll"
    "${DAZZLE_fsr_DIR}/signedbin/amd_fidelityfx_framegeneration_dx12.dll" DESTINATION share/dazzle/fsr/signedbin)
  install(FILES "${DAZZLE_fsr_DIR}/docs/license.md" DESTINATION share/dazzle/licenses RENAME FidelityFX-LICENSE)
endif()

# The program in there uses every module.
list(LENGTH DAZZLE_ENABLED_MODULES enabled_count)
list(LENGTH DAZZLE_ALL_MODULES all_count)
if(DAZZLE_BUILD_TESTS AND enabled_count EQUAL all_count)
  add_test(NAME dazzle_package_tests COMMAND "${CMAKE_COMMAND}"
    "-DDAZZLE_BINARY_DIR=${PROJECT_BINARY_DIR}"
    "-DDAZZLE_WORK=${PROJECT_BINARY_DIR}/package-tests/$<CONFIG>"
    "-DDAZZLE_CONSUMER=${CMAKE_CURRENT_SOURCE_DIR}/tests/consumer"
    "-DDAZZLE_GENERATOR=${CMAKE_GENERATOR}"
    "-DDAZZLE_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
    "-DDAZZLE_CONFIG=$<CONFIG>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/package.cmake")
  set_tests_properties(dazzle_package_tests PROPERTIES TIMEOUT 300 LABELS packaging)

  add_test(NAME dazzle_embedded_tests COMMAND "${CMAKE_COMMAND}"
    "-DDAZZLE_SOURCE=${PROJECT_SOURCE_DIR}"
    "-DDAZZLE_DOWNLOADS=${PROJECT_BINARY_DIR}/_deps"
    "-DDAZZLE_WORK=${PROJECT_BINARY_DIR}/embedded-tests/$<CONFIG>"
    "-DDAZZLE_PROJECT=${CMAKE_CURRENT_SOURCE_DIR}/tests/embedded"
    "-DDAZZLE_GENERATOR=${CMAKE_GENERATOR}"
    "-DDAZZLE_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
    "-DDAZZLE_CONFIG=$<CONFIG>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/embedded.cmake")
  set_tests_properties(dazzle_embedded_tests PROPERTIES TIMEOUT 300 LABELS packaging COST 1000)
endif()
